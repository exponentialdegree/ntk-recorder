#pragma once
#include "cleaned_wave.hpp"
namespace ntk {
inline bool liveCopy(const std::filesystem::path& source,const std::filesystem::path& target,
                     unsigned rate,std::uint32_t pcmBytes) {
    if((rate!=44100&&rate!=48000)||!pcmBytes||pcmBytes%2||pcmBytes>MaxPcmBytes||source==target)return false;
    CleanupFile in(CreateFileW(source.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    LARGE_INTEGER size{},skip{};skip.QuadPart=44;
    if(!in||!GetFileSizeEx(in.get(),&size)||size.QuadPart<static_cast<LONGLONG>(44ull+pcmBytes)
       ||!SetFilePointerEx(in.get(),skip,nullptr,FILE_BEGIN))return false;
    auto draft=target;draft+=L".partial";
    CleanupFile out(CreateFileW(draft.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(!out)return false;
    const auto header=pcmHeader(rate,pcmBytes);
    bool ok=out.write(header.data(),44);
    std::array<std::uint8_t,65536> bytes{};
    for(DWORD left=pcmBytes;ok&&left;) {
        const auto n=(std::min)(left,static_cast<DWORD>(bytes.size()));
        ok=in.read(bytes.data(),n)&&out.write(bytes.data(),n);left-=n;
    }
    if(ok)ok=FlushFileBuffers(out.get())!=FALSE;
    out.close();
    if(ok)ok=MoveFileExW(draft.c_str(),target.c_str(),MOVEFILE_WRITE_THROUGH)!=FALSE;
    if(!ok)DeleteFileW(draft.c_str());
    return ok;
}
}
