#include "wav_core.hpp"
#include <cassert>
#include <cstring>
#include <iostream>

uint32_t le32(const ntk::WaveHeader& h,unsigned n) {
    return h[n] | uint32_t(h[n+1])<<8 | uint32_t(h[n+2])<<16 | uint32_t(h[n+3])<<24;
}
int main() {
    auto header = ntk::pcmHeader(48000,9600);
    assert(!std::memcmp(header.data(),"RIFF",4));
    assert(!std::memcmp(header.data()+8,"WAVEfmt ",8));
    assert(le32(header,4)==9636 && le32(header,24)==48000 && le32(header,28)==96000);
    assert(header[20]==1 && header[22]==1 && header[32]==2 && header[34]==16);
    assert(!std::memcmp(header.data()+36,"data",4) && le32(header,40)==9600);
    assert(ntk::takePrefix(L"Voice take")==L"Voice-take");
    assert(ntk::takePrefix(L"../Road: Test / Session?")==L"Road-Test-Session");
    assert(ntk::takePrefix(L"  CON . ")==L"Voice-take");
    assert(ntk::takePrefix(L"AUX")==L"Voice-take");
    assert(ntk::takePrefix(L" Lpt7 ")==L"Voice-take");
    assert(ntk::takePrefix(L" ... ")==L"Voice-take");
    assert(ntk::takePrefix(std::wstring(90,L's')).size()==64);
    assert(ntk::recordingSample(12345,100).value==12345 && !ntk::recordingSample(12345,100).clipping);
    assert(ntk::recordingSample(-12345,100).value==-12345 && ntk::recordingSample(-12345,50).value==-6172);
    assert(ntk::recordingSample(20000,200).value==32767 && ntk::recordingSample(20000,200).clipping);
    assert(ntk::recordingSample(-20000,200).value==-32768 && ntk::recordingSample(-20000,200).clipping);
    assert(ntk::recordingSample(-32768,100).clipping && ntk::recordingSample(12345,0).value==0);
    assert(ntk::monitorSample(2000,35)==700 && ntk::monitorSample(-2000,35)==-700);
    assert(ntk::monitorSample(32767,900)==32767 && ntk::monitorSample(-32768,100)==-32768);
    assert(ntk::monitorSample(1234,0)==0 && ntk::MonitorBufferCount*ntk::ChunkSamples<=5760);
    std::cout << "WAV header, Take name and separate bounded recording/monitor gain passed.\n";
}
