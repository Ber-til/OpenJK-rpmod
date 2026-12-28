// a ship's paint (space travel's Looks, cl_space.cpp): its model drawn again with this over every surface,
// the colour the entity's (shaderRGBA) multiplied into what's there; drawn a hair nearer (polygonOffset),
// as a Ghoul2 model's second pass doesn't land at quite the same depth; and last (sort nearest), over
// hull shaders that draw late (blended, glowing)
rpmod/paint
{
	cull none
	polygonOffset
	sort nearest
	{
		map $whiteimage
		blendFunc GL_DST_COLOR GL_ZERO
		rgbGen entity
	}
}
