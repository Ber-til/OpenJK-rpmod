// a waterfall's falling streaks and its mist, drawn in place of the effect's own smoke puffs with Vulkan's
// water (r_water; FxScheduler.cpp). Lit where they are by the renderer (RB_LightSmoke, by these names)
rpmod/waterfall1
{
	cull	twosided
	{
		clampmap textures/rpmod/waterfall1
		blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
		rgbGen vertex
		alphaGen vertex
	}
}
rpmod/waterfall2
{
	cull	twosided
	{
		clampmap textures/rpmod/waterfall2
		blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
		rgbGen vertex
		alphaGen vertex
	}
}
rpmod/waterfall3
{
	cull	twosided
	{
		clampmap textures/rpmod/waterfall3
		blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
		rgbGen vertex
		alphaGen vertex
	}
}
rpmod/waterfall4
{
	cull	twosided
	{
		clampmap textures/rpmod/waterfall4
		blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
		rgbGen vertex
		alphaGen vertex
	}
}
rpmod/watermist
{
	cull	twosided
	{
		clampmap textures/rpmod/watermist
		blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
		rgbGen vertex
		alphaGen vertex
	}
}
