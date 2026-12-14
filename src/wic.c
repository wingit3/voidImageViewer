//
// Copyright 2025 voidtools / David Carpenter
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// 
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//
// WIC decode layer

#define COBJMACROS
#include "viv.h"
#include <wincodec.h>

int wic_load_filename(const wchar_t *filename,void *user_data,int (*info_callback)(void *user_data,DWORD frame_count,DWORD wide,DWORD high,int has_alpha),int (*frame_callback)(void *user_data,BYTE *bgra_pixels,UINT wide,UINT high,int delay))
{
	int ret;
	HRESULT hr;
	IWICImagingFactory *factory;
	
	ret = 0;
	factory = NULL;
	
	hr = CoCreateInstance(&CLSID_WICImagingFactory,NULL,CLSCTX_INPROC_SERVER,&IID_IWICImagingFactory,(void **)&factory);
	if (SUCCEEDED(hr))
	{
		IWICBitmapDecoder *decoder;
		
		decoder = NULL;
		hr = IWICImagingFactory_CreateDecoderFromFilename(factory,filename,NULL,GENERIC_READ,WICDecodeMetadataCacheOnDemand,&decoder);
		if (SUCCEEDED(hr))
		{
			UINT frame_count;
			
			frame_count = 0;
			if (SUCCEEDED(IWICBitmapDecoder_GetFrameCount(decoder,&frame_count)) && (frame_count > 0))
			{
				UINT i;
				
				for(i=0;i<frame_count;i++)
				{
					IWICBitmapFrameDecode *frame;
					
					frame = NULL;
					if (SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder,i,&frame)))
					{
						IWICFormatConverter *converter;
						
						converter = NULL;
						if (SUCCEEDED(IWICImagingFactory_CreateFormatConverter(factory,&converter)))
						{
							if (SUCCEEDED(IWICFormatConverter_Initialize(converter,(IWICBitmapSource *)frame,&GUID_WICPixelFormat32bppBGRA,WICBitmapDitherTypeNone,NULL,0.0,WICBitmapPaletteTypeCustom)))
							{
								UINT wide;
								UINT high;
								
								wide = 0;
								high = 0;
								if (SUCCEEDED(IWICBitmapSource_GetSize((IWICBitmapSource *)converter,&wide,&high)))
								{
									SIZE_T bytes;
									
									bytes = (SIZE_T)wide * (SIZE_T)high * 4;
									if ((wide > 0) && (high > 0) && (bytes / 4 / wide == high))
									{
										BYTE *pixels;
										
										pixels = (BYTE *)mem_alloc(bytes);
										if (pixels)
										{
											if (SUCCEEDED(IWICBitmapSource_CopyPixels((IWICBitmapSource *)converter,NULL,wide * 4,(UINT)bytes,pixels)))
											{
												if (i == 0)
												{
													if (!info_callback(user_data,frame_count,wide,high,1))
													{
														mem_free(pixels);
														IWICFormatConverter_Release(converter);
														IWICBitmapFrameDecode_Release(frame);
														IWICBitmapDecoder_Release(decoder);
														IWICImagingFactory_Release(factory);
														return ret;
													}
												}
												
												if (!frame_callback(user_data,pixels,wide,high,0))
												{
													mem_free(pixels);
													IWICFormatConverter_Release(converter);
													IWICBitmapFrameDecode_Release(frame);
													IWICBitmapDecoder_Release(decoder);
													IWICImagingFactory_Release(factory);
													return ret;
												}
												
												mem_free(pixels);
												ret = 1;
											}
											else
											{
												mem_free(pixels);
											}
										}
									}
								}
							}
							
							IWICFormatConverter_Release(converter);
						}
						
						IWICBitmapFrameDecode_Release(frame);
					}
					
					if ((i == 0) && (!ret))
					{
						break;
					}
				}
			}
			
			IWICBitmapDecoder_Release(decoder);
		}
		
		IWICImagingFactory_Release(factory);
	}
	
	return ret;
}
