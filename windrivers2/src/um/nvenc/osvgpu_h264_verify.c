/* Decode an Annex B H.264 stream with the Windows Media Foundation decoder
 * and compare each decoded luma plane with the source it was encoded from. */
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu_h264_verify.h"

static const GUID clsid_h264_decoder =
    {0x62ce7e72, 0x4c71, 0x4d20, {0xb1, 0x5d, 0x45, 0x28, 0x31, 0xa8, 0x7d, 0x9d}};

static HRESULT set_nv12_output(IMFTransform *decoder, UINT32 *width, UINT32 *height, LONG *stride)
{
    for (DWORD index = 0; ; index++) {
        IMFMediaType *type = NULL;
        GUID subtype;
        HRESULT hr = IMFTransform_GetOutputAvailableType(decoder, 0, index, &type);
        if (FAILED(hr))
            return hr;
        hr = IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype);
        if (SUCCEEDED(hr) && IsEqualGUID(&subtype, &MFVideoFormat_NV12)) {
            UINT64 size = 0;
            UINT32 value = 0;
            hr = IMFTransform_SetOutputType(decoder, 0, type, 0);
            if (SUCCEEDED(hr) && SUCCEEDED(IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &size))) {
                *width = (UINT32)(size >> 32);
                *height = (UINT32)size;
            }
            *stride = SUCCEEDED(IMFMediaType_GetUINT32(type, &MF_MT_DEFAULT_STRIDE, &value)) ?
                (LONG)value : (LONG)*width;
            IMFMediaType_Release(type);
            return hr;
        }
        IMFMediaType_Release(type);
    }
}

static double luma_psnr(const BYTE *decoded, LONG stride, const uint8_t *source, int width, int height)
{
    double sum = 0;
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++) {
            const int d = (int)decoded[(size_t)y * stride + x] - (int)source[(size_t)y * width + x];
            sum += (double)d * d;
        }
    if (sum == 0)
        return 99.0;
    return 10.0 * log10(255.0 * 255.0 * width * height / sum);
}

int osvgpu_h264_verify(const uint8_t *stream, const size_t *frame_end, int frames,
                       const uint8_t *source_luma, int width, int height, double *worst_psnr)
{
    IMFTransform *decoder = NULL;
    IMFMediaType *input = NULL;
    MFT_OUTPUT_STREAM_INFO info;
    UINT32 out_width = 0, out_height = 0;
    LONG stride = 0;
    HRESULT hr;
    int decoded = 0, fed = 0;
    bool draining = false, typed = false;

    *worst_psnr = 99.0;
    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
        return -1;
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE)))
        return -1;
    hr = CoCreateInstance(&clsid_h264_decoder, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&decoder);
    if (SUCCEEDED(hr)) hr = MFCreateMediaType(&input);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(input, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(input, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetUINT64(input, &MF_MT_FRAME_SIZE, ((UINT64)(UINT32)width << 32) | (UINT32)height);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetUINT32(input, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(hr)) hr = IMFTransform_SetInputType(decoder, 0, input, 0);
    if (SUCCEEDED(hr)) hr = set_nv12_output(decoder, &out_width, &out_height, &stride);
    if (FAILED(hr)) {
        fprintf(stderr, "h264 verify: decoder setup failed 0x%08lx\n", (unsigned long)hr);
        goto done;
    }
    typed = true;
    IMFTransform_ProcessMessage(decoder, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    IMFTransform_ProcessMessage(decoder, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    for (;;) {
        MFT_OUTPUT_DATA_BUFFER output;
        IMFSample *out_sample = NULL;
        IMFMediaBuffer *out_buffer = NULL;
        DWORD status = 0;

        memset(&output, 0, sizeof output);
        memset(&info, 0, sizeof info);
        hr = IMFTransform_GetOutputStreamInfo(decoder, 0, &info);
        if (FAILED(hr))
            break;
        if (!(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
            hr = MFCreateSample(&out_sample);
            if (SUCCEEDED(hr)) hr = MFCreateMemoryBuffer(info.cbSize ? info.cbSize : 1, &out_buffer);
            if (SUCCEEDED(hr)) hr = IMFSample_AddBuffer(out_sample, out_buffer);
            if (FAILED(hr))
                break;
            output.pSample = out_sample;
        }
        hr = IMFTransform_ProcessOutput(decoder, 0, 1, &output, &status);
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            hr = set_nv12_output(decoder, &out_width, &out_height, &stride);
        } else if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            hr = S_OK;
            if (fed < frames) {
                IMFSample *in_sample = NULL;
                IMFMediaBuffer *in_buffer = NULL;
                BYTE *data = NULL;
                const size_t begin = fed ? frame_end[fed - 1] : 0, bytes = frame_end[fed] - begin;
                hr = MFCreateSample(&in_sample);
                if (SUCCEEDED(hr)) hr = MFCreateMemoryBuffer((DWORD)bytes, &in_buffer);
                if (SUCCEEDED(hr)) hr = IMFMediaBuffer_Lock(in_buffer, &data, NULL, NULL);
                if (SUCCEEDED(hr)) {
                    memcpy(data, stream + begin, bytes);
                    IMFMediaBuffer_Unlock(in_buffer);
                    IMFMediaBuffer_SetCurrentLength(in_buffer, (DWORD)bytes);
                    IMFSample_AddBuffer(in_sample, in_buffer);
                    IMFSample_SetSampleTime(in_sample, (LONGLONG)fed * 333333);
                    IMFSample_SetSampleDuration(in_sample, 333333);
                    hr = IMFTransform_ProcessInput(decoder, 0, in_sample, 0);
                }
                if (in_buffer) IMFMediaBuffer_Release(in_buffer);
                if (in_sample) IMFSample_Release(in_sample);
                fed++;
            } else if (!draining) {
                IMFTransform_ProcessMessage(decoder, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
                IMFTransform_ProcessMessage(decoder, MFT_MESSAGE_COMMAND_DRAIN, 0);
                draining = true;
            } else {
                if (out_buffer) IMFMediaBuffer_Release(out_buffer);
                if (out_sample) IMFSample_Release(out_sample);
                break;
            }
        } else if (SUCCEEDED(hr) && output.pSample != NULL) {
            IMFMediaBuffer *frame = NULL;
            BYTE *pixels = NULL;
            DWORD length = 0;
            if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(output.pSample, &frame)) &&
                SUCCEEDED(IMFMediaBuffer_Lock(frame, &pixels, NULL, &length))) {
                if (decoded < frames && out_width >= (UINT32)width && out_height >= (UINT32)height &&
                    (size_t)length >= (size_t)labs(stride) * height) {
                    const double psnr = luma_psnr(pixels, stride, source_luma +
                        (size_t)decoded * width * height, width, height);
                    printf("decode frame %d: luma PSNR %.2f dB (%ux%u stride %ld)\n", decoded, psnr,
                           out_width, out_height, stride);
                    if (psnr < *worst_psnr)
                        *worst_psnr = psnr;
                }
                decoded++;
                IMFMediaBuffer_Unlock(frame);
            }
            if (frame) IMFMediaBuffer_Release(frame);
            if (output.pSample != out_sample)
                IMFSample_Release(output.pSample);
        }
        if (output.pEvents) IMFCollection_Release(output.pEvents);
        if (out_buffer) IMFMediaBuffer_Release(out_buffer);
        if (out_sample) IMFSample_Release(out_sample);
        if (FAILED(hr)) {
            fprintf(stderr, "h264 verify: decoder failed 0x%08lx after %d frames\n", (unsigned long)hr, decoded);
            break;
        }
    }
done:
    if (input) IMFMediaType_Release(input);
    if (decoder) IMFTransform_Release(decoder);
    MFShutdown();
    (void)typed;
    return decoded;
}
