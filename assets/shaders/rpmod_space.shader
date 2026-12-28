rpmod/hyperspace
{
	qer_editorimage	textures/rpmod/hyperspace1
	q3map_nolightmap
	{
		map textures/rpmod/hyperspace2
		blendFunc GL_ONE GL_ONE
		alphaGen entity
		tcMod scroll 1.5 0
		tcMod turb 0 0.1 0 0.1
	}
	{
		map textures/rpmod/hyperspace1
		blendFunc GL_ONE GL_ONE
		alphaGen entity
		tcMod scroll 1 0
		tcMod turb 0 0.25 0 0.25
	}
}

// space's own sky: stars only, no planet or nebula (the base game's space sky has planets painted in).
// A sector's planets are placed in it; this is every sector's sky unless it's given another
textures/skies/rpmod_stars
{
	qer_editorimage	textures/skies/rpmod_stars_ft
	surfaceparm	sky
	surfaceparm	noimpact
	surfaceparm	nomarks
	q3map_nolightmap
	skyParms	textures/skies/rpmod_stars 512 -
}
