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
#include "osvgpu/video_layout.h"

static const GUID clsid_h264_decoder =
    {0x62ce7e72, 0x4c71, 0x4d20, {0xb1, 0x5d, 0x45, 0x28, 0x31, 0xa8, 0x7d, 0x9d}};

static HRESULT set_nv12_output(IMFTransform *decoder, UINT32 *width, UINT32 *height)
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
            hr = IMFTransform_SetOutputType(decoder, 0, type, 0);
            if (SUCCEEDED(hr))
                hr = IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &size);
            if (SUCCEEDED(hr)) {
                *width = (UINT32)(size >> 32);
                *height = (UINT32)size;
            }
            IMFMediaType_Release(type);
            return hr;
        }
        IMFMediaType_Release(type);
    }
}

static HRESULT create_output_sample(IMFTransform *decoder, const MFT_OUTPUT_STREAM_INFO *info,
                                    UINT32 width, UINT32 height, IMFSample **sample,
                                    IMFMediaBuffer **buffer, LONG *pitch)
{
    IMFMediaType *type = NULL;
    UINT32 stride;
    uint32_t capacity, alignment_mask;
    HRESULT hr = IMFTransform_GetOutputCurrentType(decoder, 0, &type);
    if (FAILED(hr))
        return hr;
    hr = IMFMediaType_GetUINT32(type, &MF_MT_DEFAULT_STRIDE, &stride);
    IMFMediaType_Release(type);
    if (hr == MF_E_ATTRIBUTENOTFOUND)
        hr = MFGetStrideForBitmapInfoHeader(MFVideoFormat_NV12.Data1, width, pitch);
    else if (SUCCEEDED(hr))
        *pitch = (LONG)stride;
    if (FAILED(hr))
        return hr;

    if (!osvgpu_nv12_output_buffer(width, height, *pitch, info->cbSize, info->cbAlignment,
                                   &capacity, &alignment_mask))
        return MF_E_INVALIDMEDIATYPE;
    hr = MFCreateAlignedMemoryBuffer(capacity, alignment_mask, buffer);
    if (SUCCEEDED(hr))
        hr = MFCreateSample(sample);
    if (SUCCEEDED(hr))
        hr = IMFSample_AddBuffer(*sample, *buffer);
    return hr;
}

/* For 2D buffers Lock2DSize supplies the actual pitch and accessible
 * allocation. IMF2DBuffer::ContiguousCopyTo supplies the alternative
 * packed representation. Use the contiguous media-type stride only for
 * the exact linear buffer allocated for this ProcessOutput call. */
static HRESULT score_frame(IMFSample *sample, UINT32 out_width, UINT32 out_height,
                           const uint8_t *source, int width, int height, double *psnr,
                           size_t *row_pitch, IMFMediaBuffer *caller_buffer, LONG caller_pitch)
{
    IMFMediaBuffer *frame = NULL;
    IMF2DBuffer2 *bounded = NULL;
    IMF2DBuffer *copyable = NULL;
    struct osvgpu_video_layout layout = {0};
    DWORD count;
    double error = 0;
    HRESULT hr;

    if (out_width < (UINT32)width || out_height < (UINT32)height)
        return E_FAIL;
    hr = IMFSample_GetBufferCount(sample, &count);
    if (FAILED(hr) || count != 1)
        return E_FAIL;
    hr = IMFSample_GetBufferByIndex(sample, 0, &frame);
    if (FAILED(hr))
        return hr;

    hr = IMFMediaBuffer_QueryInterface(frame, &IID_IMF2DBuffer2, (void **)&bounded);
    if (SUCCEEDED(hr)) {
        BYTE *pixels, *start;
        LONG pitch;
        DWORD length;
        hr = IMF2DBuffer2_Lock2DSize(bounded, MF2DBuffer_LockFlags_Read,
                                     &pixels, &pitch, &start, &length);
        if (SUCCEEDED(hr)) {
            const uintptr_t offset = (uintptr_t)pixels - (uintptr_t)start;
            if (!start || !pixels || (uintptr_t)pixels < (uintptr_t)start || offset > length ||
                !osvgpu_nv12_luma_error(&layout, pixels, length - offset, pitch,
                                        out_width, out_height, source, width, height, &error))
                hr = E_FAIL;
            const HRESULT unlock = IMF2DBuffer2_Unlock2D(bounded);
            if (SUCCEEDED(hr))
                hr = unlock;
        }
        IMF2DBuffer2_Release(bounded);
    } else {
        hr = IMFMediaBuffer_QueryInterface(frame, &IID_IMF2DBuffer, (void **)&copyable);
        if (SUCCEEDED(hr)) {
            DWORD length;
            hr = IMF2DBuffer_GetContiguousLength(copyable, &length);
            if (SUCCEEDED(hr)) {
                if (!osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, out_width, out_height, 0) ||
                    length != layout.size) {
                    hr = E_FAIL;
                } else {
                    BYTE *pixels = malloc(length);
                    hr = pixels ? IMF2DBuffer_ContiguousCopyTo(copyable, pixels, length) : E_OUTOFMEMORY;
                    if (SUCCEEDED(hr) &&
                        !osvgpu_nv12_luma_error(&layout, pixels, length, out_width,
                                                out_width, out_height, source, width, height, &error))
                        hr = E_FAIL;
                    free(pixels);
                }
            }
            IMF2DBuffer_Release(copyable);
        } else if (frame == caller_buffer) {
            BYTE *pixels;
            DWORD length;
            hr = IMFMediaBuffer_Lock(frame, &pixels, NULL, &length);
            if (SUCCEEDED(hr)) {
                if (!osvgpu_nv12_luma_error(&layout, pixels, length, caller_pitch,
                                            out_width, out_height, source, width, height, &error))
                    hr = E_FAIL;
                const HRESULT unlock = IMFMediaBuffer_Unlock(frame);
                if (SUCCEEDED(hr))
                    hr = unlock;
            }
        }
    }
    IMFMediaBuffer_Release(frame);

    if (SUCCEEDED(hr)) {
        *psnr = error == 0 ? 99.0 : 10.0 * log10(255.0 * 255.0 * width * height / error);
        *row_pitch = layout.row_pitch;
    }
    return hr;
}

int osvgpu_h264_verify(const uint8_t *stream, const size_t *frame_end, int frames,
                       const uint8_t *source_luma, int width, int height, double *worst_psnr)
{
    IMFTransform *decoder = NULL;
    IMFMediaType *input = NULL;
    MFT_OUTPUT_STREAM_INFO info;
    UINT32 out_width = 0, out_height = 0;
    HRESULT hr;
    int decoded = 0, fed = 0;
    bool draining = false;
    HRESULT com_hr;

    if (width <= 0 || height <= 0)
        return -1;
    *worst_psnr = 99.0;
    com_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(com_hr) && com_hr != RPC_E_CHANGED_MODE)
        return -1;
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        if (SUCCEEDED(com_hr))
            CoUninitialize();
        return -1;
    }
    hr = CoCreateInstance(&clsid_h264_decoder, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&decoder);
    if (SUCCEEDED(hr)) hr = MFCreateMediaType(&input);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(input, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(input, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetUINT64(input, &MF_MT_FRAME_SIZE, ((UINT64)(UINT32)width << 32) | (UINT32)height);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetUINT32(input, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(hr)) hr = IMFTransform_SetInputType(decoder, 0, input, 0);
    if (SUCCEEDED(hr)) hr = set_nv12_output(decoder, &out_width, &out_height);
    if (FAILED(hr)) {
        fprintf(stderr, "h264 verify: decoder setup failed 0x%08lx\n", (unsigned long)hr);
        goto done;
    }
    IMFTransform_ProcessMessage(decoder, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    IMFTransform_ProcessMessage(decoder, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    for (;;) {
        MFT_OUTPUT_DATA_BUFFER output;
        IMFSample *out_sample = NULL;
        IMFMediaBuffer *out_buffer = NULL;
        DWORD status = 0;
        LONG caller_pitch = 0;

        memset(&output, 0, sizeof output);
        memset(&info, 0, sizeof info);
        hr = IMFTransform_GetOutputStreamInfo(decoder, 0, &info);
        if (SUCCEEDED(hr) &&
            !(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                              MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
            hr = create_output_sample(decoder, &info, out_width, out_height,
                                      &out_sample, &out_buffer, &caller_pitch);
            output.pSample = out_sample;
        }
        if (SUCCEEDED(hr))
            hr = IMFTransform_ProcessOutput(decoder, 0, 1, &output, &status);
        if (SUCCEEDED(hr) && output.pSample &&
            (output.dwStatus & MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) != MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) {
            double psnr;
            size_t pitch;
            hr = decoded < frames ? score_frame(output.pSample, out_width, out_height,
                source_luma + (size_t)decoded * width * height, width, height, &psnr, &pitch,
                output.pSample == out_sample ? out_buffer : NULL, caller_pitch) : E_FAIL;
            if (SUCCEEDED(hr)) {
                printf("decode frame %d: luma PSNR %.2f dB (%ux%u pitch %zu)\n", decoded, psnr,
                       out_width, out_height, pitch);
                if (psnr < *worst_psnr)
                    *worst_psnr = psnr;
                decoded++;
            }
        }
        if (output.pEvents) IMFCollection_Release(output.pEvents);
        if (output.pSample && output.pSample != out_sample)
            IMFSample_Release(output.pSample);
        if (out_buffer) IMFMediaBuffer_Release(out_buffer);
        if (out_sample) IMFSample_Release(out_sample);

        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            hr = set_nv12_output(decoder, &out_width, &out_height);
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
                break;
            }
        }
        if (FAILED(hr)) {
            fprintf(stderr, "h264 verify: decoder failed 0x%08lx after %d frames\n", (unsigned long)hr, decoded);
            break;
        }
    }
done:
    if (input) IMFMediaType_Release(input);
    if (decoder) IMFTransform_Release(decoder);
    MFShutdown();
    if (SUCCEEDED(com_hr))
        CoUninitialize();
    return FAILED(hr) ? -1 : decoded;
}
