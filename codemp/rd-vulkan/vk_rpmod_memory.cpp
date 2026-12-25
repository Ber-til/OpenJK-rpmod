/*
===========================================================================
Copyright (C) 2026, OpenJK contributors

This file is part of the OpenJK source code.

OpenJK is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

// vk_rpmod_memory.cpp -- OpenJK-rpmod: what the Vulkan renderer holds in memory (/vkmem).
//
// Every vkAllocateMemory goes through here (the function pointer is swapped once the device's are
// found), kept with its size, the kind of memory it's in and the name the caller gave it
// (vk_rpmod_memTag, set by VK_ALLOCATE_MEMORY and our own effects' images). /vkmem lists them by
// name, the drawing images one by one, and the textures by kind with the biggest.

#include "tr_local.h"
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <algorithm>

const char *vk_rpmod_memTag = NULL;

typedef struct {
	VkDeviceSize	size;
	uint32_t		type;
	std::string		tag;
} rpMemBlock_t;

static std::map<uint64_t, rpMemBlock_t>	rp_blocks;
static std::mutex						rp_lock;
static PFN_vkAllocateMemory				rp_realAlloc;
static PFN_vkFreeMemory					rp_realFree;

static VKAPI_ATTR VkResult VKAPI_CALL RP_AllocateMemory( VkDevice device, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *callbacks, VkDeviceMemory *memory ) {
	const char *tag = vk_rpmod_memTag;
	const VkResult res = rp_realAlloc( device, info, callbacks, memory );

	vk_rpmod_memTag = NULL;
	if ( res == VK_SUCCESS && memory && *memory != VK_NULL_HANDLE ) {
		std::lock_guard<std::mutex> hold( rp_lock );
		rpMemBlock_t &b = rp_blocks[(uint64_t)*memory];

		b.size = info->allocationSize;
		b.type = info->memoryTypeIndex;
		b.tag = tag ? tag : "other";
	}
	return res;
}

static VKAPI_ATTR void VKAPI_CALL RP_FreeMemory( VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *callbacks ) {
	if ( memory != VK_NULL_HANDLE ) {
		std::lock_guard<std::mutex> hold( rp_lock );

		rp_blocks.erase( (uint64_t)memory );
	}
	rp_realFree( device, memory, callbacks );
}

// once the device's functions are found: a new device, nothing of the last one's left
void vk_rpmod_memory_hook( void ) {
	{
		std::lock_guard<std::mutex> hold( rp_lock );

		rp_blocks.clear();
	}
	rp_realAlloc = qvkAllocateMemory;
	rp_realFree = qvkFreeMemory;
	qvkAllocateMemory = RP_AllocateMemory;
	qvkFreeMemory = RP_FreeMemory;
}

static float RP_MB( double bytes ) {
	return (float)( bytes / ( 1024.0 * 1024.0 ) );
}

// a texture's bytes on the card, roughly: its size, the bytes a pixel takes in its format, its mips
static double RP_ImageBytes( const image_t *image ) {
	double bpp;

	switch ( image->internalFormat ) {
		case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
		case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:	bpp = 0.5; break;
		case VK_FORMAT_BC3_UNORM_BLOCK:			bpp = 1.0; break;
		case VK_FORMAT_R8_UNORM:				bpp = 1.0; break;
		case VK_FORMAT_R5G6B5_UNORM_PACK16:
		case VK_FORMAT_B5G6R5_UNORM_PACK16:
		case VK_FORMAT_R4G4B4A4_UNORM_PACK16:
		case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
		case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
		case VK_FORMAT_R5G5B5A1_UNORM_PACK16:	bpp = 2.0; break;
		case VK_FORMAT_R16G16B16A16_SFLOAT:
		case VK_FORMAT_R16G16B16A16_UNORM:		bpp = 8.0; break;
		default:								bpp = 4.0; break;
	}
	return (double)image->uploadWidth * image->uploadHeight * bpp * ( image->mipLevels > 1 ? 4.0 / 3.0 : 1.0 );
}

static const char *RP_ImageKind( const image_t *image ) {
	const char *n = image->imgName ? image->imgName : "";

	if ( image->isLightmap || !Q_stricmpn( n, "*lightmap", 9 ) || !Q_stricmpn( n, "$lightmap", 9 ) || !Q_stricmpn( n, "_lightmap", 9 ) )
		return "lightmaps";
	if ( !Q_stricmpn( n, "models/players/", 15 ) )
		return "player models";
	if ( !Q_stricmpn( n, "models/", 7 ) )
		return "other models";
	if ( !Q_stricmpn( n, "textures/", 9 ) || !Q_stricmpn( n, "maps/", 5 ) )
		return "map textures";
	if ( !Q_stricmpn( n, "gfx/", 4 ) )
		return "effects, HUD";
	if ( !Q_stricmpn( n, "menu/", 5 ) || !Q_stricmpn( n, "fonts/", 6 ) )
		return "menus, fonts";
	if ( n[0] == '*' || n[0] == '$' )
		return "made in game";
	return "other";
}

typedef struct {
	std::string		name;
	double			card, system;
	int				count;
} rpMemRow_t;

static bool RP_RowBigger( const rpMemRow_t &a, const rpMemRow_t &b ) {
	return a.card + a.system > b.card + b.system;
}

/*
===============
/vkmem: what the renderer holds, by name, then the drawing images, then the textures
===============
*/
void vk_rpmod_memory_f( void ) {
	VkPhysicalDeviceMemoryProperties props;
	std::map<std::string, rpMemRow_t> byTag;
	std::vector<rpMemRow_t> rows;
	double card = 0.0, system = 0.0;
	int blocks = 0;
	const qboolean all = (qboolean)( ri.Cmd_Argc() > 1 && !Q_stricmp( ri.Cmd_Argv( 1 ), "all" ) );

	if ( !vk.device || !rp_realAlloc ) {
		ri.Printf( PRINT_ALL, "The Vulkan renderer isn't running.\n" );
		return;
	}
	qvkGetPhysicalDeviceMemoryProperties( vk.physical_device, &props );

	{
		std::lock_guard<std::mutex> hold( rp_lock );

		blocks = (int)rp_blocks.size();
		for ( std::map<uint64_t, rpMemBlock_t>::const_iterator it = rp_blocks.begin(); it != rp_blocks.end(); ++it ) {
			const rpMemBlock_t &b = it->second;
			const qboolean local = (qboolean)( b.type < props.memoryTypeCount
				&& ( props.memoryTypes[b.type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ) );
			rpMemRow_t &r = byTag[b.tag];

			r.name = b.tag;
			if ( local )
				r.card += (double)b.size, card += (double)b.size;
			else
				r.system += (double)b.size, system += (double)b.size;
			r.count++;
		}
	}
	for ( std::map<std::string, rpMemRow_t>::const_iterator it = byTag.begin(); it != byTag.end(); ++it )
		rows.push_back( it->second );
	std::sort( rows.begin(), rows.end(), RP_RowBigger );

	ri.Printf( PRINT_ALL, "^3Vulkan memory^7: %.0f MB on the graphics card, %.0f MB in the computer's memory (for the card to read), %i blocks\n",
		RP_MB( card ), RP_MB( system ), blocks );
	ri.Printf( PRINT_ALL, "%s %dx%d, %d samples (r_ext_multisample), %s colour (r_hdr)\n",
		vk.fboActive ? "Drawn through images (r_fbo 1)" : "Drawn straight to the window (r_fbo 0)",
		glConfig.vidWidth, glConfig.vidHeight, (int)vkSamples,
		vk.color_format == VK_FORMAT_R16G16B16A16_UNORM || vk.color_format == VK_FORMAT_R16G16B16A16_SFLOAT ? "16-bit" : "8-bit" );
	ri.Printf( PRINT_ALL, "\n^3By what it's for^7 (MB on the card / in memory, blocks):\n" );
	for ( size_t i = 0; i < rows.size(); i++ ) {
		const rpMemRow_t &r = rows[i];

		if ( !all && i >= 25 && r.card + r.system < 1024.0 * 1024.0 ) {
			ri.Printf( PRINT_ALL, "  ... %i more under 1 MB (/vkmem all lists them)\n", (int)( rows.size() - i ) );
			break;
		}
		ri.Printf( PRINT_ALL, "  %8.1f %7.1f %5i  %s\n", RP_MB( r.card ), RP_MB( r.system ), r.count, r.name.c_str() );
	}

	vk_rpmod_attachments_report();

	// the textures: what the chunks hold, then by kind, then the biggest
	{
		double reserved = 0.0, used = 0.0, kindTotal = 0.0;
		std::map<std::string, rpMemRow_t> kinds;
		std::vector<rpMemRow_t> biggest;
		int i;

		for ( i = 0; i < vk_world.num_image_chunks; i++ ) {
			reserved += vk_world.image_chunks[i].size;
			used += vk_world.image_chunks[i].used;
		}
		ri.Printf( PRINT_ALL, "\n^3Textures^7: %i chunks of %.0f MB, %.0f MB reserved, %.0f MB used; %s\n",
			vk_world.num_image_chunks, RP_MB( vk.image_chunk_size ), RP_MB( reserved ), RP_MB( used ),
			vk.compressed_format ? "compressed (r_ext_compress_textures 1)" : "^1not compressed^7 (r_ext_compress_textures 0)" );

		for ( i = 0; i < (int)tr.images.count; i++ ) {
			const image_t *image = tr.images.items[i];
			double bytes;

			if ( !image || image->handle == VK_NULL_HANDLE || image->asyncBorrowed )
				continue;
			bytes = RP_ImageBytes( image );
			rpMemRow_t &k = kinds[RP_ImageKind( image )];
			k.name = RP_ImageKind( image );
			k.card += bytes;
			k.count++;
			kindTotal += bytes;

			rpMemRow_t one;
			one.name = va( "%s (%ux%u%s)", image->imgName ? image->imgName : "?", image->uploadWidth, image->uploadHeight,
				image->internalFormat == VK_FORMAT_BC3_UNORM_BLOCK ? ", compressed" : "" );
			one.card = bytes;
			one.system = 0.0;
			one.count = 1;
			biggest.push_back( one );
		}
		rows.clear();
		for ( std::map<std::string, rpMemRow_t>::const_iterator it = kinds.begin(); it != kinds.end(); ++it )
			rows.push_back( it->second );
		std::sort( rows.begin(), rows.end(), RP_RowBigger );
		ri.Printf( PRINT_ALL, "By kind, worked out from their sizes (%.0f MB in all):\n", RP_MB( kindTotal ) );
		for ( size_t j = 0; j < rows.size(); j++ )
			ri.Printf( PRINT_ALL, "  %8.1f MB %5i  %s\n", RP_MB( rows[j].card ), rows[j].count, rows[j].name.c_str() );

		std::sort( biggest.begin(), biggest.end(), RP_RowBigger );
		ri.Printf( PRINT_ALL, "The biggest:\n" );
		for ( size_t j = 0; j < biggest.size() && j < ( all ? 60u : 15u ); j++ )
			ri.Printf( PRINT_ALL, "  %8.1f MB  %s\n", RP_MB( biggest[j].card ), biggest[j].name.c_str() );
	}
}
