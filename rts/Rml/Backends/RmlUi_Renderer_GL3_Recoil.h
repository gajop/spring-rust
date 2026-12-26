/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

/*
 * This source file is derived from the source code of RmlUi, the HTML/CSS Interface Middleware
 *
 * For the latest information, see http://github.com/mikke89/RmlUi
 *
 * Copyright (c) 2008-2010 CodePoint Ltd, Shift Technology Ltd
 * Copyright (c) 2019-2024 The RmlUi Team, and contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 *
 */

#ifndef RMLUI_BACKENDS_RENDERER_GL3_RECOIL_H
#define RMLUI_BACKENDS_RENDERER_GL3_RECOIL_H

#include "Rendering/Shaders/Shader.h"

#include <RmlUi/Core/RenderInterface.h>
#include <RmlUi/Core/Types.h>
#include <bitset>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

enum class ProgramId;
enum class UniformId;

namespace Gfx {
	struct ProgramData;
	struct FramebufferData;
}

namespace Shader
{
	struct IShaderObject;
	struct IProgramObject;
}

class RenderInterface_GL3_Recoil : public Rml::RenderInterface
{
public:
	RenderInterface_GL3_Recoil();
	~RenderInterface_GL3_Recoil() override;

	// Returns true if the renderer was successfully constructed.
	explicit operator bool() const;

	// Whether distance-field text can be drawn; everything else works without its shader.
	bool CanDrawDistanceFields() const;

	// The viewport should be updated whenever the window size changes.
	void SetViewport(int viewport_width, int viewport_height, int viewport_offset_x = 0, int viewport_offset_y = 0);

	// Sets up OpenGL states for taking rendering commands from RmlUi.
	void BeginFrame();
	void EndFrame();
	// The frame that has begun is laid over the screen as if everything in it had been drawn a first
	// time straight onto the screen (RmlGui::DrawWithFrame). Off again at the next BeginFrame.
	void LayTwice() { lay_twice = true; }

	// Optional, can be used to clear the framebuffer.
	void Clear();

	// -- Inherited from Rml::RenderInterface --

	Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices) override;
	void RenderGeometry(Rml::CompiledGeometryHandle handle, Rml::Vector2f translation, Rml::TextureHandle texture) override;
	void ReleaseGeometry(Rml::CompiledGeometryHandle handle) override;

	Rml::TextureHandle LoadTexture(Rml::Vector2i& texture_dimensions, const Rml::String& source) override;
	Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source_data, Rml::Vector2i source_dimensions) override;
	void ReleaseTexture(Rml::TextureHandle texture_handle) override;

	void EnableScissorRegion(bool enable) override;
	void SetScissorRegion(Rml::Rectanglei region) override;

	void EnableClipMask(bool enable) override;
	void RenderToClipMask(Rml::ClipMaskOperation mask_operation, Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation) override;

	void SetTransform(const Rml::Matrix4f* transform) override;

	Rml::LayerHandle PushLayer() override;
	void CompositeLayers(Rml::LayerHandle source, Rml::LayerHandle destination, Rml::BlendMode blend_mode,
						 Rml::Span<const Rml::CompiledFilterHandle> filters) override;
	void PopLayer() override;

	Rml::TextureHandle SaveLayerAsTexture() override;

	Rml::CompiledFilterHandle SaveLayerAsMaskImage() override;

	Rml::CompiledFilterHandle CompileFilter(const Rml::String& name, const Rml::Dictionary& parameters) override;
	void ReleaseFilter(Rml::CompiledFilterHandle filter) override;

	Rml::CompiledShaderHandle CompileShader(const Rml::String& name, const Rml::Dictionary& parameters) override;
	void RenderShader(Rml::CompiledShaderHandle shader_handle, Rml::CompiledGeometryHandle geometry_handle, Rml::Vector2f translation,
					  Rml::TextureHandle texture) override;
	void ReleaseShader(Rml::CompiledShaderHandle effect_handle) override;

	// The pointer in window pixels, for game shaders (`glsl` decorators and filters).
	void SetPointer(int x, int y) { pointer = Rml::Vector2f(float(x), float(y)); }

	// Can be passed to RenderGeometry() to enable texture rendering without changing the bound texture.
	static constexpr Rml::TextureHandle TextureEnableWithoutBinding = Rml::TextureHandle(-1);
	// Can be passed to RenderGeometry() to leave the bound texture and used program unchanged.
	static constexpr Rml::TextureHandle TexturePostprocess = Rml::TextureHandle(-2);

	// A single-channel signed distance field (128 at the edge, `spread` texels of distance on
	// each side of it), filtered and mipmapped. Geometry drawn with it goes through the
	// distance-field text program instead of the plain texture one (FontEngineDistanceField).
	Rml::TextureHandle GenerateDistanceFieldTexture(Rml::Span<const Rml::byte> source_data, Rml::Vector2i source_dimensions, float spread);

private:
	Shader::IProgramObject* UseProgram(ProgramId program_id);
	int GetUniformLocation(const char* name) const;
	void SubmitTransformUniform(Rml::Vector2f translation);

	void BlitLayerToPostprocessPrimary(Rml::LayerHandle layer_handle);
	void BlitLayerToPostprocessPrimary(Rml::LayerHandle layer_handle, Rml::Rectanglei region);
	void RenderFilters(Rml::Span<const Rml::CompiledFilterHandle> filter_handles);

	void SetScissor(Rml::Rectanglei region, bool vertically_flip = false);

	void DrawFullscreenQuad();
	void DrawFullscreenQuad(Rml::Vector2f uv_offset, Rml::Vector2f uv_scaling = Rml::Vector2f(1.f));

	// A game's GLSL (`RmlUi_GameShaders.h`), compiled once per source text; null when it failed.
	Shader::IProgramObject* GameProgram(const Rml::String& path, const Rml::String& source, bool filter);
	std::unordered_map<std::string, Shader::IProgramObject*> game_programs;
	int game_program_count = 0;
	Rml::Vector2f pointer = {-1e6f, -1e6f};
	// What the engine had bound to the second texture unit, from a frame's first game filter to its end.
	int texture1_backup = -1;

	void RenderBlur(float sigma, const Gfx::FramebufferData& source_destination, const Gfx::FramebufferData& temp, Rml::Rectanglei window_flipped);

	// Damage tiles (`RmlDamageRects`): the base layer is cleared, resolved and laid over the
	// screen only in the tiles something was drawn in this frame, and left transparent for the
	// next one, instead of all three over the whole screen every frame. Anything that needs the
	// whole layer (a pushed layer, a transform, a filter) falls back to the whole screen.
public:
	// The share of the screen the last frame's layer covered (1 without damage tiles).
	float LastDamageShare() const { return damage_share; }
	int LastDamageRects() const { return damage_rects; }
private:
	float damage_share = 1.0f;
	int damage_rects = 0;
	void MarkDamage(Rml::Vector2f lo, Rml::Vector2f hi, Rml::Vector2f translation);
	std::vector<Rml::Rectanglei> DamageRects() const;
	static constexpr int DamageTile = 64;
	std::vector<std::uint8_t> damage_tiles;

	// Distance-field textures and their spread in texels (GenerateDistanceFieldTexture).
	std::unordered_map<Rml::TextureHandle, float> distance_field_textures;
	int damage_cols = 0, damage_rows = 0;
	int damage_width = 0, damage_height = 0;
	bool damage_enabled = true;
	bool damage_all = true;
	bool layer_clean = false;
	bool transform_set = false;
	bool lay_twice = false;
	Rml::Rectanglei damage_scissor = Rml::Rectanglei::MakeInvalid();

	static constexpr size_t MaxNumPrograms = 32;
	std::bitset<MaxNumPrograms> program_transform_dirty;

	Rml::Matrix4f transform;
	Rml::Matrix4f projection;

	ProgramId active_program_id = {};
	Rml::Rectanglei scissor_state;

	int viewport_width = 0;
	int viewport_height = 0;
	int viewport_offset_x = 0;
	int viewport_offset_y = 0;

	Rml::CompiledGeometryHandle fullscreen_quad_geometry = {};

	Rml::UniquePtr<const Gfx::ProgramData> program_data;

	/*
	    Manages render targets, including the layer stack and postprocessing framebuffers.

	    Layers can be pushed and popped, creating new framebuffers as needed. Typically, geometry is rendered to the top
	    layer. The layer framebuffers may have MSAA enabled.

	    Postprocessing framebuffers are separate from the layers, and are commonly used to apply texture-wide effects
	    such as filters. They are used both as input and output during rendering, and do not use MSAA.
	*/
	class RenderLayerStack {
	public:
		RenderLayerStack();
		~RenderLayerStack();

		// Push a new layer. All references to previously retrieved layers are invalidated.
		Rml::LayerHandle PushLayer();

		// Pop the top layer. All references to previously retrieved layers are invalidated.
		void PopLayer();

		[[nodiscard]] const Gfx::FramebufferData& GetLayer(Rml::LayerHandle layer) const;
		[[nodiscard]] const Gfx::FramebufferData& GetTopLayer() const;
		[[nodiscard]] Rml::LayerHandle GetTopLayerHandle() const;
		[[nodiscard]] bool HasActiveLayer() const { return layers_size > 0; }

		const Gfx::FramebufferData& GetPostprocessPrimary() { return EnsureFramebufferPostprocess(0); }
		const Gfx::FramebufferData& GetPostprocessSecondary() { return EnsureFramebufferPostprocess(1); }
		const Gfx::FramebufferData& GetPostprocessTertiary() { return EnsureFramebufferPostprocess(2); }
		const Gfx::FramebufferData& GetBlendMask() { return EnsureFramebufferPostprocess(3); }
		// Made on first use: a game filter's blurred input uses it with the tertiary one.
		const Gfx::FramebufferData& GetPostprocessScratch() { return EnsureFramebufferPostprocess(4); }

		void SwapPostprocessPrimarySecondary();

		void BeginFrame(int new_width, int new_height);
		void EndFrame();

	private:
		void DestroyFramebuffers();
		const Gfx::FramebufferData& EnsureFramebufferPostprocess(int index);

		int width = 0, height = 0;

		// The number of active layers is manually tracked since we re-use the framebuffers stored in the fb_layers stack.
		int layers_size = 0;

		Rml::Vector<Gfx::FramebufferData> fb_layers;
		Rml::Vector<Gfx::FramebufferData> fb_postprocess;
	};

	RenderLayerStack render_layers;

	struct GLStateBackup {
		bool enable_cull_face;
		bool enable_blend;
		bool enable_stencil_test;
		bool enable_scissor_test;
		bool enable_depth_test;

		int viewport[4];
		int scissor[4];

		int active_texture;

		int stencil_clear_value;
		float color_clear_value[4];
		unsigned char color_writemask[4];

		int blend_equation_rgb;
		int blend_equation_alpha;
		int blend_src_rgb;
		int blend_dst_rgb;
		int blend_src_alpha;
		int blend_dst_alpha;

		struct Stencil {
			int func;
			int ref;
			int value_mask;
			int writemask;
			int fail;
			int pass_depth_fail;
			int pass_depth_pass;
		};
		Stencil stencil_front;
		Stencil stencil_back;
	};
	GLStateBackup glstate_backup = {};
};

#endif
