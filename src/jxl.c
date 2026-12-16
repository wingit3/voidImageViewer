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
// JPEG XL decode layer. Files are decoded twice: once to count displayed
// frames and collect their delays, then once more to deliver pixels. This
// avoids holding every animation frame in memory at once.
//

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jxl.h"
#include "jxl/decode.h"

#define _JXL_MAX_FRAMES 100000

static int _jxl_has_signature(const BYTE *data,size_t size)
{
	if (size >= 12)
	{
		static const BYTE container_signature[12] = {0,0,0,12,'J','X','L',' ',0xD,0xA,0x87,0xA};
		if (memcmp(data,container_signature,sizeof(container_signature)) == 0)
		{
			return 1;
		}
	}
	return (size >= 2) && (data[0] == 0xff) && (data[1] == 0x0a);
}

static int _jxl_delay(const JxlBasicInfo *info,const JxlFrameHeader *header)
{
	__int64 delay;
	
	if ((!info->have_animation) || (!header->duration))
	{
		return 0;
	}
	
	if ((info->animation.tps_numerator) && (info->animation.tps_denominator))
	{
		delay = ((__int64)header->duration * 1000 * info->animation.tps_denominator) / info->animation.tps_numerator;
	}
	else
	{
		delay = (__int64)header->duration * 1000;
	}
	if (delay < 1)
	{
		delay = 100;
	}
	if (delay > 60000)
	{
		delay = 60000;
	}
	return (int)delay;
}

static int _jxl_push_delay(int **delays,DWORD *count,DWORD *allocated,int delay)
{
	if (*count == *allocated)
	{
		DWORD new_allocated;
		int *new_delays;
		
		if (*allocated > (_JXL_MAX_FRAMES / 2))
		{
			new_allocated = _JXL_MAX_FRAMES;
		}
		else
		{
			new_allocated = *allocated ? *allocated * 2 : 8;
		}
		if (new_allocated <= *allocated)
		{
			return 0;
		}
		new_delays = (int *)realloc(*delays,(size_t)new_allocated * sizeof(int));
		if (!new_delays)
		{
			return 0;
		}
		*delays = new_delays;
		*allocated = new_allocated;
	}
	(*delays)[*count] = delay;
	(*count)++;
	return 1;
}

static int _jxl_scan(const BYTE *data,size_t size,JxlBasicInfo *out_info,int **out_delays,DWORD *out_frame_count)
{
	JxlDecoder *decoder;
	JxlBasicInfo info;
	int *delays;
	DWORD frame_count;
	DWORD delays_allocated;
	int success;
	
	decoder = NULL;
	delays = NULL;
	frame_count = 0;
	delays_allocated = 0;
	success = 0;
	
	decoder = JxlDecoderCreate(NULL);
	if (!decoder)
	{
		goto cleanup;
	}
	if ((JxlDecoderSubscribeEvents(decoder,JXL_DEC_BASIC_INFO|JXL_DEC_FRAME) != JXL_DEC_SUCCESS) ||
		(JxlDecoderSetInput(decoder,data,size) != JXL_DEC_SUCCESS))
	{
		goto cleanup;
	}
	JxlDecoderCloseInput(decoder);
	
	memset(&info,0,sizeof(info));
	for(;;)
	{
		JxlDecoderStatus status;
		
		status = JxlDecoderProcessInput(decoder);
		if (status == JXL_DEC_BASIC_INFO)
		{
			if (JxlDecoderGetBasicInfo(decoder,&info) != JXL_DEC_SUCCESS)
			{
				goto cleanup;
			}
			if ((!info.xsize) || (!info.ysize) ||
				(info.xsize > 0x7fffffffU) || (info.ysize > 0x7fffffffU) ||
				((__int64)info.xsize * (__int64)info.ysize > 0x7fffffff))
			{
				goto cleanup;
			}
		}
		else if (status == JXL_DEC_FRAME)
		{
			JxlFrameHeader header;
			
			memset(&header,0,sizeof(header));
			if (JxlDecoderGetFrameHeader(decoder,&header) != JXL_DEC_SUCCESS)
			{
				goto cleanup;
			}
			if (!_jxl_push_delay(&delays,&frame_count,&delays_allocated,_jxl_delay(&info,&header)))
			{
				goto cleanup;
			}
		}
		else if (status == JXL_DEC_FULL_IMAGE)
		{
			continue;
		}
		else if (status == JXL_DEC_SUCCESS)
		{
			break;
		}
		else
		{
			goto cleanup;
		}
	}
	
	if ((!frame_count) || (frame_count > _JXL_MAX_FRAMES))
	{
		goto cleanup;
	}
	
	*out_info = info;
	*out_delays = delays;
	*out_frame_count = frame_count;
	delays = NULL;
	success = 1;

cleanup:
	free(delays);
	if (decoder)
	{
		JxlDecoderDestroy(decoder);
	}
	return success;
}

static int _jxl_set_output_profile(JxlDecoder *decoder)
{
	JxlColorEncoding color_encoding;
	
	memset(&color_encoding,0,sizeof(color_encoding));
	color_encoding.color_space = JXL_COLOR_SPACE_RGB;
	color_encoding.white_point = JXL_WHITE_POINT_D65;
	color_encoding.primaries = JXL_PRIMARIES_SRGB;
	color_encoding.transfer_function = JXL_TRANSFER_FUNCTION_SRGB;
	color_encoding.rendering_intent = JXL_RENDERING_INTENT_PERCEPTUAL;
	return JxlDecoderSetOutputColorProfile(decoder,&color_encoding,NULL,0) == JXL_DEC_SUCCESS;
}

static void _jxl_to_bgra(BYTE *pixels,DWORD count,int premultiplied)
{
	DWORD i;
	
	for(i=0;i<count;i++)
	{
		BYTE *p;
		int r;
		int g;
		int b;
		int a;
		
		p = pixels + (size_t)i * 4;
		r = p[0];
		g = p[1];
		b = p[2];
		a = p[3];
		
		if ((premultiplied) && (a) && (a < 255))
		{
			r = (r * 255) / a;
			g = (g * 255) / a;
			b = (b * 255) / a;
			if (r > 255) r = 255;
			if (g > 255) g = 255;
			if (b > 255) b = 255;
		}
		
		p[0] = (BYTE)b;
		p[1] = (BYTE)g;
		p[2] = (BYTE)r;
		p[3] = (BYTE)a;
	}
}

static int _jxl_decode_frames(const BYTE *data,size_t size,const JxlBasicInfo *info,const int *delays,DWORD frame_count,void *user_data,int (*frame_callback)(void *user_data,BYTE *bgra_pixels,UINT wide,UINT high,int delay))
{
	JxlDecoder *decoder;
	JxlPixelFormat format;
	BYTE *pixels;
	size_t pixels_size;
	DWORD frame_index;
	DWORD frames_delivered;
	int color_profile_set;
	int success;
	
	decoder = NULL;
	pixels = NULL;
	pixels_size = 0;
	frame_index = 0;
	frames_delivered = 0;
	color_profile_set = 0;
	success = 0;
	
	format.num_channels = 4;
	format.data_type = JXL_TYPE_UINT8;
	format.endianness = JXL_LITTLE_ENDIAN;
	format.align = 0;
	
	decoder = JxlDecoderCreate(NULL);
	if (!decoder)
	{
		goto cleanup;
	}
	if ((JxlDecoderSubscribeEvents(decoder,JXL_DEC_BASIC_INFO|JXL_DEC_COLOR_ENCODING|JXL_DEC_FRAME|JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS) ||
		(JxlDecoderSetInput(decoder,data,size) != JXL_DEC_SUCCESS))
	{
		goto cleanup;
	}
	JxlDecoderCloseInput(decoder);
	
	for(;;)
	{
		JxlDecoderStatus status;
		
		status = JxlDecoderProcessInput(decoder);
		if (status == JXL_DEC_BASIC_INFO)
		{
			JxlBasicInfo current_info;
			
			memset(&current_info,0,sizeof(current_info));
			if ((JxlDecoderGetBasicInfo(decoder,&current_info) != JXL_DEC_SUCCESS) ||
				(current_info.xsize != info->xsize) || (current_info.ysize != info->ysize))
			{
				goto cleanup;
			}
		}
		else if (status == JXL_DEC_COLOR_ENCODING)
		{
			if (!_jxl_set_output_profile(decoder))
			{
				goto cleanup;
			}
			color_profile_set = 1;
		}
		else if (status == JXL_DEC_FRAME)
		{
			if (frame_index >= frame_count)
			{
				goto cleanup;
			}
		}
		else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER)
		{
			size_t buffer_size;
			
			if (!color_profile_set)
			{
				goto cleanup;
			}
			if ((JxlDecoderImageOutBufferSize(decoder,&format,&buffer_size) != JXL_DEC_SUCCESS) ||
				(buffer_size < (size_t)info->xsize * (size_t)info->ysize * 4))
			{
				goto cleanup;
			}
			if (buffer_size > pixels_size)
			{
				BYTE *new_pixels;
				
				new_pixels = (BYTE *)realloc(pixels,buffer_size);
				if (!new_pixels)
				{
					goto cleanup;
				}
				pixels = new_pixels;
				pixels_size = buffer_size;
			}
			memset(pixels,0,buffer_size);
			if (JxlDecoderSetImageOutBuffer(decoder,&format,pixels,buffer_size) != JXL_DEC_SUCCESS)
			{
				goto cleanup;
			}
		}
		else if (status == JXL_DEC_FULL_IMAGE)
		{
			DWORD pixel_count;
			
			if (frame_index >= frame_count)
			{
				goto cleanup;
			}
			pixel_count = info->xsize * info->ysize;
			_jxl_to_bgra(pixels,pixel_count,(int)info->alpha_premultiplied);
			frame_index++;
			frames_delivered++;
			if (!frame_callback(user_data,pixels,(UINT)info->xsize,(UINT)info->ysize,delays[frame_index - 1]))
			{
				success = 1;
				goto cleanup;
			}
		}
		else if (status == JXL_DEC_SUCCESS)
		{
			break;
		}
		else
		{
			goto cleanup;
		}
	}
	
	if ((!frames_delivered) || (frame_index != frame_count))
	{
		goto cleanup;
	}
	success = 1;

cleanup:
	free(pixels);
	if (decoder)
	{
		JxlDecoderDestroy(decoder);
	}
	return success;
}

int jxl_load_filename(const wchar_t *filename,void *user_data,int (*info_callback)(void *user_data,DWORD frame_count,DWORD wide,DWORD high,int has_alpha),int (*frame_callback)(void *user_data,BYTE *bgra_pixels,UINT wide,UINT high,int delay))
{
	FILE *file;
	BYTE *file_data;
	__int64 file_size;
	JxlBasicInfo info;
	int *delays;
	DWORD frame_count;
	int success;
	
	file_data = NULL;
	delays = NULL;
	success = 0;
	
	if ((!filename) || (!info_callback) || (!frame_callback))
	{
		return 0;
	}
	
	file = _wfopen(filename,L"rb");
	if (!file)
	{
		return 0;
	}
	if ((_fseeki64(file,0,SEEK_END) != 0) || ((file_size = _ftelli64(file)) < 2) ||
		(file_size > 0x7fffffff))
	{
		fclose(file);
		return 0;
	}
	_fseeki64(file,0,SEEK_SET);
	file_data = (BYTE *)malloc((size_t)file_size);
	if ((!file_data) || (fread(file_data,1,(size_t)file_size,file) != (size_t)file_size))
	{
		free(file_data);
		fclose(file);
		return 0;
	}
	fclose(file);
	
	if (!_jxl_has_signature(file_data,(size_t)file_size))
	{
		goto cleanup;
	}
	if (!_jxl_scan(file_data,(size_t)file_size,&info,&delays,&frame_count))
	{
		goto cleanup;
	}
	if (!info_callback(user_data,frame_count,info.xsize,info.ysize,(int)(info.alpha_bits != 0)))
	{
		goto cleanup;
	}
	success = _jxl_decode_frames(file_data,(size_t)file_size,&info,delays,frame_count,user_data,frame_callback);

cleanup:
	free(delays);
	free(file_data);
	return success;
}
