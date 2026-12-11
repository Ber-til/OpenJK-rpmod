/*
===========================================================================
Copyright (C) 2026, OpenJK-rpmod contributors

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

// OpenJK-rpmod: the Vulkan renderer's DXT5 compressor (stb_dxt), so model textures loading in the background
// are compressed on the worker thread instead of by the driver at upload, which is slow for a big texture
// (tr_image.cpp, R_QueueAsyncImage)

#define STB_DXT_IMPLEMENTATION
#include "../rd-vulkan/utils/stb_dxt.h"
