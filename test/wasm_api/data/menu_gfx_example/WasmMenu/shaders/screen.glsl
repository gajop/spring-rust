// A filter: redraws what the body drew. Colour: tint. Number: vignette. The `barrel kx ky` in the
// filter's declaration bends the picture; rml_barrel() gives the pixel to sample, and the engine
// hit-tests clicks through the same bend.
void main() {
	vec2 src = rml_barrel(rml_screen());
	vec2 c = (src - u_rect.xy) / u_rect.zw * 2.0 - 1.0;
	float inside = step(abs(c.x), 1.0) * step(abs(c.y), 1.0);
	vec4 picture = rml_sample(src);
	float vignette = 1.0 - u_params[0] * dot(c, c) * 0.5;
	finalColor = vec4(picture.rgb * mix(vec3(1.0), u_colors[0].rgb, 0.15) * vignette, picture.a) * inside;
}
