// aisp_capture: minimal Media Foundation capture probe for the Apple ISP camera
// (run sheet CAM-E4).  Lists video capture devices, opens the one whose name
// contains --match (default "Apple ISP"), selects NV12 at --width x --height,
// reads --frames frames, prints one JSON line with the measured rate, and
// saves the first frame as <out>.nv12 and its luma plane as <out>.pgm.
//
// Build (builder, ARM64): see drivers/webcam/README.md.
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <stdio.h>
#include <wchar.h>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

template <class T> static void Release(T **p)
{
    if (*p) {
        (*p)->Release();
        *p = nullptr;
    }
}

static int Fail(const char *what, HRESULT hr)
{
    printf("{\"ok\":false,\"step\":\"%s\",\"hr\":\"0x%08lx\"}\n", what, (unsigned long)hr);
    return 1;
}

int wmain(int argc, wchar_t **argv)
{
    const wchar_t *match = L"Apple ISP", *out = L"aisp-frame";
    UINT32 width = 1280, height = 720, frames = 60;
    bool list = false;
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--list"))
            list = true;
        else if (!wcscmp(argv[i], L"--match") && i + 1 < argc)
            match = argv[++i];
        else if (!wcscmp(argv[i], L"--width") && i + 1 < argc)
            width = (UINT32)_wtoi(argv[++i]);
        else if (!wcscmp(argv[i], L"--height") && i + 1 < argc)
            height = (UINT32)_wtoi(argv[++i]);
        else if (!wcscmp(argv[i], L"--frames") && i + 1 < argc)
            frames = (UINT32)_wtoi(argv[++i]);
        else if (!wcscmp(argv[i], L"--out") && i + 1 < argc)
            out = argv[++i];
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) || FAILED(hr = MFStartup(MF_VERSION)))
        return Fail("startup", hr);

    IMFAttributes *attr = nullptr;
    IMFActivate **devs = nullptr;
    UINT32 count = 0;
    if (FAILED(hr = MFCreateAttributes(&attr, 1)) ||
        FAILED(hr = attr->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)) ||
        FAILED(hr = MFEnumDeviceSources(attr, &devs, &count)))
        return Fail("enumerate", hr);

    int chosen = -1;
    for (UINT32 i = 0; i < count; i++) {
        WCHAR *name = nullptr;
        UINT32 len = 0;
        if (SUCCEEDED(devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len))) {
            if (list)
                wprintf(L"device %u: %s\n", i, name);
            if (chosen < 0 && wcsstr(name, match))
                chosen = (int)i;
            CoTaskMemFree(name);
        }
    }
    if (list)
        return 0;
    if (chosen < 0)
        return Fail("no-device", MF_E_NOT_FOUND);

    IMFMediaSource *src = nullptr;
    IMFSourceReader *reader = nullptr;
    IMFMediaType *type = nullptr;
    if (FAILED(hr = devs[chosen]->ActivateObject(IID_PPV_ARGS(&src))))
        return Fail("activate", hr);
    if (FAILED(hr = MFCreateSourceReaderFromMediaSource(src, nullptr, &reader)))
        return Fail("reader", hr);
    if (FAILED(hr = MFCreateMediaType(&type)) || FAILED(hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(hr = type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12)) ||
        FAILED(hr = MFSetAttributeSize(type, MF_MT_FRAME_SIZE, width, height)) ||
        FAILED(hr = reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, type)))
        return Fail("set-type", hr);

    LARGE_INTEGER freq, t0 = {0}, t1 = {0};
    QueryPerformanceFrequency(&freq);
    UINT32 got = 0, bytesFirst = 0;
    LONGLONG firstTs = -1, lastTs = -1;
    for (UINT32 k = 0; k < frames + 5 && got < frames; k++) {
        DWORD stream = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = nullptr;
        if (FAILED(hr = reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &stream, &flags, &ts, &sample)))
            return Fail("read", hr);
        if (flags & MF_SOURCE_READERF_ERROR)
            return Fail("stream-error", E_FAIL);
        if (!sample)
            continue;
        if (got == 0) {
            QueryPerformanceCounter(&t0);
            firstTs = ts;
            IMFMediaBuffer *buf = nullptr;
            BYTE *data = nullptr;
            DWORD len = 0;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && SUCCEEDED(buf->Lock(&data, nullptr, &len))) {
                bytesFirst = len;
                wchar_t path[MAX_PATH];
                FILE *f = nullptr;
                swprintf_s(path, L"%s.nv12", out);
                if (!_wfopen_s(&f, path, L"wb") && f) {
                    fwrite(data, 1, len, f);
                    fclose(f);
                }
                swprintf_s(path, L"%s.pgm", out);
                if (!_wfopen_s(&f, path, L"wb") && f && len >= width * height) {
                    fprintf(f, "P5\n%u %u\n255\n", width, height);
                    fwrite(data, 1, (size_t)width * height, f);
                    fclose(f);
                }
                buf->Unlock();
            }
            Release(&buf);
        }
        lastTs = ts;
        got++;
        Release(&sample);
    }
    QueryPerformanceCounter(&t1);
    double secs = got > 1 ? (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart : 0.0;
    double tsSecs = got > 1 ? (double)(lastTs - firstTs) / 1e7 : 0.0;
    printf("{\"ok\":%s,\"frames\":%u,\"width\":%u,\"height\":%u,\"first_frame_bytes\":%u,"
           "\"wall_fps\":%.2f,\"timestamp_fps\":%.2f}\n",
           got == frames ? "true" : "false", got, width, height, bytesFirst,
           secs > 0 ? (got - 1) / secs : 0.0, tsSecs > 0 ? (got - 1) / tsSecs : 0.0);

    Release(&type);
    Release(&reader);
    if (src)
        src->Shutdown();
    Release(&src);
    for (UINT32 i = 0; i < count; i++)
        devs[i]->Release();
    CoTaskMemFree(devs);
    Release(&attr);
    MFShutdown();
    CoUninitialize();
    return got == frames ? 0 : 2;
}
