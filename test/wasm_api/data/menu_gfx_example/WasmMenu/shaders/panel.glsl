// A decorator: fills the element's box. Colours: base, lines. Numbers: rings, speed.
// rml_local() is this pixel from the box's top-left; u_size the box; u_pointer the pointer there.
void main(void) {
	vec2 p = rml_local() / u_size - 0.5;
	float rings = u_params[0];
	float speed = u_params[1];
	float r = length(p * vec2(u_size.x / u_size.y, 1.0));
	float wave = 0.5 + 0.5 * sin(r * rings * 6.2831853 - u_time * speed * 6.2831853);
	float near = 1.0 - smoothstep(0.0, 80.0 * u_dp, length(rml_local() - u_pointer));
	vec3 colour = mix(u_colors[0].rgb, u_colors[1].rgb, wave * 0.6 + near * 0.4);
	// Premultiplied output; fragColor.a is the element's opacity.
	finalColor = vec4(colour, 1.0) * fragColor.a;
}
