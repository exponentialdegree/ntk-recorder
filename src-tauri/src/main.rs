#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use std::{
    env,
    fs,
    io::{BufRead, BufReader, Read},
    path::PathBuf,
    process::{Child, Command, Stdio},
    sync::{
        atomic::{AtomicBool, Ordering},
        mpsc, Arc, Mutex,
    },
    thread,
    time::{Duration, Instant},
};
use tauri::{
    webview::{NewWindowResponse, PageLoadEvent}, AppHandle, LogicalSize, Manager, PhysicalPosition,
    PhysicalSize, RunEvent, Url, WebviewUrl, WebviewWindowBuilder, WindowEvent,
};

type Engine = Arc<Mutex<Option<Child>>>;

fn stop_engine(engine: &Engine) {
    let Some(mut child) = engine.lock().ok().and_then(|mut value| value.take()) else {
        return;
    };

    // EOF tells the writer to stop accepting new requests, finalize the WAV, and
    // cancel any compressed copy. The Python waiter also notices a shell crash.
    drop(child.stdin.take());
    let start = Instant::now();
    while start.elapsed() < Duration::from_secs(5) {
        match child.try_wait() {
            Ok(Some(_)) => return,
            Ok(None) => thread::sleep(Duration::from_millis(80)),
            Err(_) => break,
        }
    }
    let _ = child.kill();
    let _ = child.wait();
}

fn start_engine(engine: &Engine, folder: PathBuf) -> Result<Url, Box<dyn std::error::Error>> {
    let exe = env::current_exe()?.with_file_name(if cfg!(windows) {
        "ntk-recorder-engine.exe"
    } else {
        "ntk-recorder-engine"
    });
    let mut command = Command::new(exe);
    command
        .arg("--desktop")
        .arg("--port")
        .arg("0")
        .arg("--folder")
        .arg(folder)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::null());
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        command.creation_flags(0x0800_0000); // CREATE_NO_WINDOW
    }
    let mut child = command.spawn()?;
    let stdout = child.stdout.take().ok_or("Missing engine output")?;
    *engine.lock().map_err(|_| "Engine lock failed")? = Some(child);
    let (tx, rx) = mpsc::channel();
    thread::spawn(move || {
        let mut line = String::new();
        let result = BufReader::new(stdout).take(1024).read_line(&mut line);
        let _ = tx.send(result.map(|_| line));
    });
    let line = rx.recv_timeout(Duration::from_secs(75))??;
    let value = line.trim().strip_prefix("NTK_RECORDER_READY ").ok_or("Engine did not start")?;
    let url = Url::parse(value)?;
    let key = url.path().trim_matches('/');
    if url.scheme() != "http"
        || url.host_str() != Some("127.0.0.1")
        || !url.port().is_some_and(|p| p >= 1024)
        || url.path().len() != 50
        || key.len() != 48
        || !key.bytes().all(|b| b.is_ascii_hexdigit())
        || url.query().is_some()
        || url.fragment().is_some()
        || !url.username().is_empty()
        || url.password().is_some()
    {
        return Err("Engine returned an invalid local endpoint".into());
    }
    Ok(url)
}

type Geometry = (PhysicalSize<u32>, PhysicalPosition<i32>, bool);

fn make_recorder(
    app: &AppHandle,
    url: Url,
    smoke: Option<PathBuf>,
) -> Result<(), Box<dyn std::error::Error>> {
    let navigation = url.clone();
    let initial = url.clone();
    let app_control = app.clone();
    let old_geometry: Arc<Mutex<Option<Geometry>>> = Arc::new(Mutex::new(None));
    let closing = Arc::new(AtomicBool::new(false));
    let allow_close = Arc::new(AtomicBool::new(false));
    let command_allowed = allow_close.clone();
    let command_closing = closing.clone();

    let window = WebviewWindowBuilder::new(app, "main", WebviewUrl::External(url))
        .title("NTK Recorder")
        .inner_size(1120.0, 760.0)
        .min_inner_size(375.0, 210.0)
        .center()
        // The trusted local UI has no Tauri permission or bridge for native filesystem access.
        .initialization_script("window.__NTK_RECORDER_DESKTOP__ = true;")
        .on_new_window(|_, _| NewWindowResponse::Deny)
        .on_navigation(move |target| {
            if target.origin() != navigation.origin() || target.query().is_some() {
                return false;
            }
            if target.path() == navigation.path() {
                return true;
            }
            let Some(action) = target.path().strip_prefix(navigation.path()) else {
                return false;
            };
            if !matches!(action, "__desktop/mini" | "__desktop/restore" | "__desktop/drag" | "__desktop/close") {
                return false;
            }
            let action = action.to_owned();
            let state = old_geometry.clone();
            let approved = command_allowed.clone();
            let is_closing = command_closing.clone();
            let handle = app_control.clone();
            let _ = app_control.run_on_main_thread(move || {
                let Some(win) = handle.get_webview_window("main") else { return; };
                let Ok(mut geometry) = state.lock() else { return; };
                match action.as_str() {
                    "__desktop/mini" if geometry.is_none() => {
                        if let (Ok(size), Ok(position), Ok(max)) =
                            (win.inner_size(), win.outer_position(), win.is_maximized())
                        {
                            *geometry = Some((size, position, max));
                            if max {
                                let _ = win.unmaximize();
                            }
                            let _ = win.set_size(LogicalSize::new(420.0, 270.0));
                            let _ = win.set_always_on_top(true);
                            let _ = win.set_title("NTK Recorder · Mini");
                        }
                    }
                    "__desktop/restore" => {
                        if let Some((size, position, max)) = geometry.take() {
                            let _ = win.set_always_on_top(false);
                            let _ = win.set_size(size);
                            let _ = win.set_position(position);
                            if max {
                                let _ = win.maximize();
                            }
                            let _ = win.set_title("NTK Recorder");
                        }
                    }
                    "__desktop/drag" if geometry.is_some() => {
                        let _ = win.start_dragging();
                    }
                    "__desktop/close" if is_closing.load(Ordering::SeqCst) => {
                        approved.store(true, Ordering::SeqCst);
                        let _ = win.close();
                    }
                    _ => {}
                }
            });
            false
        })
        .on_page_load(move |_, page| {
            if matches!(page.event(), PageLoadEvent::Finished) && page.url() == &initial {
                // Only the CI-launched app writes this marker into a designated temp directory.
                if let Some(dir) = &smoke {
                    let _ = fs::write(dir.join("desktop-ready.txt"), initial.as_str());
                }
            }
        })
        .build()?;

    let window_close = window.clone();
    window.on_window_event(move |event| {
        if let WindowEvent::CloseRequested { api, .. } = event {
            if allow_close.load(Ordering::SeqCst) {
                return;
            }
            api.prevent_close();
            if closing.swap(true, Ordering::SeqCst) {
                return;
            }
            // Prefer draining the AudioWorklet in the original window; the sidecar
            // still finalizes already acknowledged PCM if the webview cannot answer.
            let _ = window_close.eval("window.__ntkCloseRecorder?.()");
            let win = window_close.clone();
            let approved = allow_close.clone();
            thread::spawn(move || {
                thread::sleep(Duration::from_secs(6));
                if !approved.swap(true, Ordering::SeqCst) {
                    let _ = win.close();
                }
            });
        }
    });

    Ok(())
}

fn main() {
    let engine: Engine = Arc::new(Mutex::new(None));
    let startup = engine.clone();
    let app = tauri::Builder::default()
        .setup(move |app| {
            let here = app.handle().clone();
            let app_path = app.path();
            let folder = app_path
                .audio_dir()
                .or_else(|_| app_path.app_data_dir())?
                .join("NTK Recordings");
            let smoke = if env::args().any(|a| a == "--smoke-test") {
                env::var_os("NTK_RECORDER_SMOKE_DIR")
                    .map(PathBuf::from)
                    .filter(|path| path.is_absolute() && path.is_dir())
            } else {
                None
            };
            let folder = smoke.as_ref().map(|dir| dir.join("recordings")).unwrap_or(folder);
            thread::spawn(move || {
                let result = start_engine(&startup, folder).ok();
                let ui = here.clone();
                let _ = here.run_on_main_thread(move || {
                    if let Some(url) = result {
                        if make_recorder(&ui, url, smoke).is_ok() {
                            return;
                        }
                    }
                    stop_engine(&startup);
                    if WebviewWindowBuilder::new(&ui, "startup-error", WebviewUrl::App("index.html".into()))
                        .title("NTK Recorder")
                        .inner_size(580.0, 250.0)
                        .build()
                        .is_err()
                    {
                        ui.exit(1);
                    }
                });
            });
            Ok(())
        })
        .build(tauri::generate_context!())
        .expect("Failed to initialize the NTK Recorder Windows application");
    app.run(move |_, event| {
        if matches!(event, RunEvent::Exit) {
            stop_engine(&engine);
        }
    });
}
