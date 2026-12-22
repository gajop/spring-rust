#version 120

// note: gl_ModelViewMatrix actually only contains the
// model matrix, view matrix is on the projection stack

varying vec4 vertexWorldPos;
varying vec3 cameraDir;
varying float fogFactor;
varying vec3 normalv;

#ifdef MODEL_PIECE_BATCH
	// ModelPieceBatch: the matrix and team color of each piece are attributes
	attribute vec3 vertexPos;
	attribute vec3 vertexNormal;
	attribute vec4 vertexTexCoords;
	attribute mat4 instanceMatrix;
	attribute vec4 instanceColor;
	varying vec4 teamColor;

	#define MODEL_MATRIX  instanceMatrix
	#define NORMAL_MATRIX GetNormalMatrix()
	#define VERTEX_POS    vec4(vertexPos, 1.0)
	#define VERTEX_NORMAL vertexNormal
	#define VERTEX_UV     vertexTexCoords.st

	// the inverse transpose, as gl_NormalMatrix: a projectile's axes need not be orthogonal
	mat3 GetNormalMatrix()
	{
		vec3 x = instanceMatrix[0].xyz;
		vec3 y = instanceMatrix[1].xyz;
		vec3 z = instanceMatrix[2].xyz;
		vec3 yz = cross(y, z);
		return mat3(yz, cross(z, x), cross(x, y)) / dot(x, yz);
	}
#else
	#define MODEL_MATRIX  gl_ModelViewMatrix
	#define NORMAL_MATRIX gl_NormalMatrix
	#define VERTEX_POS    gl_Vertex
	#define VERTEX_NORMAL gl_Normal
	#define VERTEX_UV     gl_MultiTexCoord0.st
#endif

#if (USE_SHADOWS == 1)
	uniform mat4 shadowMatrix;
	varying vec4 shadowVertexPos;
#endif

void main(void)
{
	normalv = NORMAL_MATRIX * VERTEX_NORMAL;

	gl_ClipVertex  = MODEL_MATRIX * VERTEX_POS; // M (!)
	gl_Position    = gl_ProjectionMatrix * gl_ClipVertex;

	vertexWorldPos = gl_ClipVertex;

	vec4 cameraPos = gl_ProjectionMatrixInverse * vec4(0, 0, 0, 1); cameraPos.xyz /= cameraPos.w;

	cameraDir      = vertexWorldPos.xyz - cameraPos.xyz;

#if (USE_SHADOWS == 1)
	shadowVertexPos = shadowMatrix * vertexWorldPos;
	shadowVertexPos.xy += vec2(0.5);
#endif

	gl_TexCoord[0].st = VERTEX_UV;
#ifdef MODEL_PIECE_BATCH
	teamColor = instanceColor;
#endif

#if (DEFERRED_MODE == 0)
	float fogCoord = length(cameraDir.xyz);
	fogFactor = (gl_Fog.end - fogCoord) * gl_Fog.scale; //gl_Fog.scale := 1.0 / (gl_Fog.end - gl_Fog.start)
	fogFactor = clamp(fogFactor, 0.0, 1.0);
#endif
}
