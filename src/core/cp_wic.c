/*
 * Channel Packer - Windows Imaging Component fallback loader.
 * Used for anything stb_image / the DDS loader cannot read: TIFF, JPEG XR,
 * and whatever extra codecs the system has (WebP, HEIC, AVIF, RAW...).
 * Pixels are requested in straight (non-premultiplied) RGBA.
 */
#ifdef _WIN32
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cp_core.h"
#include "cp_internal.h"

/* Defined locally so we do not depend on which GUIDs an import library exports. */
static const GUID k_CLSID_WICImagingFactory = { 0xcacaf262, 0x9370, 0x4615, { 0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a } };
static const GUID k_IID_IWICImagingFactory  = { 0xec5ec8a9, 0xc395, 0x4314, { 0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70 } };
static const GUID k_IID_IWICPixelFormatInfo = { 0xe8eda601, 0x3d48, 0x431a, { 0xab, 0x44, 0x69, 0x05, 0x9b, 0xe8, 0x8b, 0xbe } };
static const GUID k_Fmt32bppRGBA = { 0xf5c7ad2d, 0x6a8d, 0x43dd, { 0xa7, 0xa8, 0xa2, 0x99, 0x35, 0x26, 0x1a, 0xe9 } };
static const GUID k_Fmt64bppRGBA = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x16 } };

cp_image *cp_load_wic(const char *path, char *err, int errlen)
{
    wchar_t wpath[4096];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 4096)) { cp_seterr(err, errlen, "Bad path"); return NULL; }

    HRESULT hr_init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IWICImagingFactory *fac = NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapSource *conv = NULL;
    IWICComponentInfo *ci = NULL;
    IWICPixelFormatInfo *pfi = NULL;
    cp_image *img = NULL;
    UINT w = 0, h = 0, chans = 4, bpp = 32;
    WICPixelFormatGUID srcfmt;

    if (FAILED(CoCreateInstance(&k_CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &k_IID_IWICImagingFactory, (void **)&fac))) goto fail;
    if (FAILED(IWICImagingFactory_CreateDecoderFromFilename(fac, wpath, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) goto fail;
    if (FAILED(IWICBitmapDecoder_GetFrame(dec, 0, &frame))) goto fail;
    if (FAILED(IWICBitmapFrameDecode_GetSize(frame, &w, &h)) || !w || !h) goto fail;
    if (SUCCEEDED(IWICBitmapFrameDecode_GetPixelFormat(frame, &srcfmt)) &&
        SUCCEEDED(IWICImagingFactory_CreateComponentInfo(fac, &srcfmt, &ci)) &&
        SUCCEEDED(IWICComponentInfo_QueryInterface(ci, &k_IID_IWICPixelFormatInfo, (void **)&pfi))) {
        IWICPixelFormatInfo_GetChannelCount(pfi, &chans);
        IWICPixelFormatInfo_GetBitsPerPixel(pfi, &bpp);
    }
    if (chans < 1) chans = 1;
    {
        const int bpc = (int)(bpp / chans);
        const int wide = bpc > 8;
        if (FAILED(WICConvertBitmapSource(wide ? &k_Fmt64bppRGBA : &k_Fmt32bppRGBA, (IWICBitmapSource *)frame, &conv))) goto fail;
        img = cp_alloc((int)w, (int)h, wide ? CP_U16 : CP_U8);
        if (!img) goto fail;
        const UINT stride = w * (wide ? 8 : 4);
        if (FAILED(IWICBitmapSource_CopyPixels(conv, NULL, stride, stride * h, (BYTE *)img->data))) { cp_free(img); img = NULL; goto fail; }
        img->src_bits = bpc;
        img->src_channels = chans > 4 ? 4 : (int)chans;
        snprintf(img->format, sizeof img->format, "WIC");
        const char *dot = strrchr(path, '.');
        if (dot && strlen(dot) < 10) {
            char up[12] = { 0 };
            for (int i = 0; dot[i + 1] && i < 10; i++) up[i] = (char)((dot[i + 1] >= 'a' && dot[i + 1] <= 'z') ? dot[i + 1] - 32 : dot[i + 1]);
            snprintf(img->format, sizeof img->format, "%s", up);
        }
    }
fail:
    if (!img) cp_seterr(err, errlen, "Windows Imaging Component could not decode the file");
    if (pfi) IWICPixelFormatInfo_Release(pfi);
    if (ci) IWICComponentInfo_Release(ci);
    if (conv) IWICBitmapSource_Release(conv);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (dec) IWICBitmapDecoder_Release(dec);
    if (fac) IWICImagingFactory_Release(fac);
    if (SUCCEEDED(hr_init)) CoUninitialize();
    return img;
}
#endif
