#if (GL_FRAGMENT_PRECISION_HIGH == 1)
// ancient GL3 ATI drivers confuse GLSL for GLSL-ES and require this
precision highp float;
#else
precision mediump float;
#endif

#ifdef SHADOWGEN_PROGRAM_INSTANCED
	// ModelPieceBatch: the matrix of each piece is an attribute
	in vec3 vertexPos;
	in vec3 vertexNormal;
	in vec4 vertexTexCoords;
	in mat4 instanceMatrix;

	#define MODEL_VIEW_MATRIX instanceMatrix
	#define VERTEX_POS        vec4(vertexPos, 1.0)
	#define VERTEX_NORMAL     vertexNormal
	#define VERTEX_TEXCOORD   vec4(vertexTexCoords.st, 0.0, 1.0)
#else
	#define MODEL_VIEW_MATRIX gl_ModelViewMatrix
	#define VERTEX_POS        gl_Vertex
	#define VERTEX_NORMAL     gl_Normal
	#define VERTEX_TEXCOORD   gl_MultiTexCoord0
#endif

void main() {
	#if 0
		mat3 normalMatrix = mat3(transpose(inverse(MODEL_VIEW_MATRIX)));
	#else
		mat3 normalMatrix = mat3(MODEL_VIEW_MATRIX);
	#endif

	vec4 lightVertexPos = MODEL_VIEW_MATRIX * VERTEX_POS;
	vec3 lightVertexNormal = normalize(normalMatrix * VERTEX_NORMAL);

	float NdotL = clamp(dot(lightVertexNormal, vec3(0.0, 0.0, 1.0)), 0.0, 1.0);

	//use old bias formula from GetShadowPCFRandom(), but this time to write down shadow depth map values
	const float cb = 1e-6;
	float bias = cb * tan(acos(NdotL));
	bias = clamp(bias, 0.0, 100.0 * cb);

	lightVertexPos.xy += vec2(0.5);
	lightVertexPos.z  += bias;

	gl_Position = gl_ProjectionMatrix * lightVertexPos;

	gl_ClipVertex  = VERTEX_POS;
	gl_TexCoord[0] = VERTEX_TEXCOORD;
}