/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "RmlUi_GameShaders.h"

#include <RmlUi/Core/CompiledFilterShader.h>
#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/Geometry.h>
#include <RmlUi/Core/Log.h>
#include <RmlUi/Core/Mesh.h>
#include <RmlUi/Core/MeshUtilities.h>
#include <RmlUi/Core/PropertyDefinition.h>
#include <RmlUi/Core/PropertyDictionary.h>
#include <RmlUi/Core/RenderBox.h>
#include <RmlUi/Core/RenderManager.h>
#include <RmlUi/Core/StringUtilities.h>

#include <RmlUi/Core/ObserverPtr.h>
#include <RmlUi/Core/StyleSheetTypes.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <memory>
#include <vector>

namespace RmlGui {

namespace {

struct ShaderValues {
	Rml::String path;
	Rml::String source;
	std::array<Rml::Colourb, GameShaderColors> colors = {};
	std::array<float, GameShaderParams> params = {};
};

// The shader's file: a path in the archives RmlUi reads (the game's, or the menu's), from their
// root, through RmlUi's file interface, so the same archives and modes as the document's images.
bool LoadSource(const Rml::Property* path_property, ShaderValues& out)
{
	const Rml::String name = path_property->Get<Rml::String>();
	if (name.empty())
		return false;
	out.path = (name[0] == '/') ? name.substr(1) : name;
	if (!Rml::GetFileInterface()->LoadFile(out.path, out.source) || out.source.empty()) {
		Rml::Log::Message(Rml::Log::LT_WARNING, "glsl: shader file '%s' not found", out.path.c_str());
		return false;
	}
	return true;
}

template<typename Ids>
void ReadValues(const Rml::PropertyDictionary& properties, const Ids& color_ids,
	const std::array<Rml::PropertyId, GameShaderParams>& param_ids, ShaderValues& out)
{
	for (int i = 0; i < GameShaderColors; i++) {
		if (const Rml::Property* p = properties.GetProperty(color_ids[i]))
			out.colors[i] = p->Get<Rml::Colourb>();
	}
	for (int i = 0; i < GameShaderParams; i++) {
		if (const Rml::Property* p = properties.GetProperty(param_ids[i]))
			out.params[i] = p->Get<float>();
	}
}

Rml::Dictionary ShaderDictionary(const ShaderValues& values)
{
	Rml::Dictionary dict;
	dict.emplace("path", Rml::Variant(values.path));
	dict.emplace("source", Rml::Variant(values.source));
	for (int i = 0; i < GameShaderColors; i++)
		dict.emplace("color" + std::to_string(i), Rml::Variant(values.colors[i]));
	for (int i = 0; i < GameShaderParams; i++)
		dict.emplace("param" + std::to_string(i), Rml::Variant(values.params[i]));
	return dict;
}

float DensityRatio(Rml::Element* element)
{
	const Rml::Context* context = element->GetContext();
	return context ? context->GetDensityIndependentPixelRatio() : 1.0f;
}

struct DecoratorElementData {
	// Declared first, destroyed last: the compiled shader points at it until it is released.
	GameShaderLive live;
	Rml::Geometry geometry;
	Rml::CompiledShader shader;
	Rml::String params_text;
};

class GameShaderDecorator : public Rml::Decorator {
public:
	explicit GameShaderDecorator(ShaderValues&& values) : values(std::move(values)) {}

	Rml::DecoratorDataHandle GenerateElementData(Rml::Element* element, Rml::BoxArea paint_area) const override
	{
		Rml::RenderManager* render_manager = element->GetRenderManager();
		if (!render_manager)
			return INVALID_DECORATORDATAHANDLE;

		const Rml::RenderBox render_box = element->GetRenderBox(paint_area);
		const Rml::Vector2f dimensions = render_box.GetFillSize();

		auto data = std::make_unique<DecoratorElementData>();
		Rml::Dictionary dict = ShaderDictionary(values);
		dict.emplace("dimensions", Rml::Variant(dimensions));
		dict.emplace("dp", Rml::Variant(DensityRatio(element)));
		dict.emplace("live", Rml::Variant(static_cast<void*>(&data->live)));
		data->shader = render_manager->CompileShader("glsl", dict);
		if (!data->shader)
			return INVALID_DECORATORDATAHANDLE;

		Rml::Mesh mesh;
		const Rml::byte alpha = Rml::byte(element->GetComputedValues().opacity() * 255.f);
		Rml::MeshUtilities::GenerateBackground(mesh, render_box, Rml::ColourbPremultiplied(alpha, alpha));
		const Rml::Vector2f offset = render_box.GetFillOffset();
		for (Rml::Vertex& vertex: mesh.vertices)
			vertex.tex_coord = (vertex.position - offset) / dimensions;
		data->geometry = render_manager->MakeGeometry(std::move(mesh));

		return reinterpret_cast<Rml::DecoratorDataHandle>(data.release());
	}

	void ReleaseElementData(Rml::DecoratorDataHandle handle) const override
	{
		delete reinterpret_cast<DecoratorElementData*>(handle);
	}

	void RenderElement(Rml::Element* element, Rml::DecoratorDataHandle handle) const override
	{
		auto* data = reinterpret_cast<DecoratorElementData*>(handle);
		UpdateParams(element, *data);
		data->geometry.Render(element->GetAbsoluteOffset(Rml::BoxArea::Border), {}, data->shader);
	}

private:
	// `shader-params="a b c"`: numbers the game sets each frame without restyling the element.
	static void UpdateParams(Rml::Element* element, DecoratorElementData& data)
	{
		const Rml::Variant* attribute = element->GetAttribute("shader-params");
		if (attribute == nullptr) {
			data.live.override_params = false;
			data.params_text.clear();
			return;
		}
		const Rml::String text = attribute->Get<Rml::String>();
		if (data.live.override_params && text == data.params_text)
			return;
		data.params_text = text;
		data.live.params = {};
		const char* cursor = text.c_str();
		for (int i = 0; i < GameShaderParams; i++) {
			char* end = nullptr;
			const float value = std::strtof(cursor, &end);
			if (end == cursor)
				break;
			data.live.params[i] = value;
			cursor = end;
		}
		data.live.override_params = true;
	}

	ShaderValues values;
};

// Elements whose `filter` has a glsl declaration with a barrel: the pointer is bent through them
// (MapPointerThroughFilters). Entries whose element is gone or no longer has one are dropped there.
std::vector<Rml::ObserverPtr<Rml::Element>> barrel_elements;

void RememberBarrelElement(Rml::Element* element)
{
	for (const auto& known: barrel_elements) {
		if (known.get() == element)
			return;
	}
	barrel_elements.push_back(element->GetObserverPtr());
}

class GameShaderFilter : public Rml::Filter {
public:
	GameShaderFilter(ShaderValues&& values, Rml::NumericValue blur, bool has_barrel, Rml::Vector2f barrel)
		: values(std::move(values)), blur(blur), has_barrel(has_barrel), barrel(barrel) {}

	Rml::CompiledFilter CompileFilter(Rml::Element* element) const override
	{
		Rml::Dictionary dict = ShaderDictionary(values);
		dict.emplace("blur", Rml::Variant(Blur(element)));
		dict.emplace("dp", Rml::Variant(DensityRatio(element)));
		dict.emplace("barrel", Rml::Variant(has_barrel ? barrel : Rml::Vector2f(0.0f)));
		// The shader's u_rect is the element's border box (not the region the filter draws, which
		// a blur or the screen's edge changes), so its picture and the bent pointer agree.
		dict.emplace("element", Rml::Variant(static_cast<void*>(element)));
		if (has_barrel)
			RememberBarrelElement(element);
		return element->GetRenderManager()->CompileFilter("glsl", dict);
	}

	void ExtendInkOverflow(Rml::Element* element, Rml::Rectanglef& scissor_region) const override
	{
		const float sigma = Blur(element);
		if (sigma > 0.0f)
			scissor_region = scissor_region.Extend(3.0f * sigma);
	}

private:
	float Blur(Rml::Element* element) const
	{
		return Rml::Any(blur.unit & Rml::Unit::LENGTH) ? element->ResolveLength(blur) : 0.0f;
	}

	ShaderValues values;
	Rml::NumericValue blur;
	bool has_barrel;
	Rml::Vector2f barrel;
};

std::unique_ptr<GameShaderDecoratorInstancer> decorator_instancer;
std::unique_ptr<GameShaderFilterInstancer> filter_instancer;

} // namespace

GameShaderDecoratorInstancer::GameShaderDecoratorInstancer()
{
	Rml::String names = "path";
	path_id = RegisterProperty("path", "").AddParser("string").GetId();
	for (int i = 0; i < GameShaderColors; i++) {
		const Rml::String name = "color" + std::to_string(i);
		color_ids[i] = RegisterProperty(name, "transparent").AddParser("color").GetId();
		names += ", " + name;
	}
	for (int i = 0; i < GameShaderParams; i++) {
		const Rml::String name = "param" + std::to_string(i);
		param_ids[i] = RegisterProperty(name, "0").AddParser("number").GetId();
		names += ", " + name;
	}
	RegisterShorthand("decorator", names, Rml::ShorthandType::FallThrough);
}

Rml::SharedPtr<Rml::Decorator> GameShaderDecoratorInstancer::InstanceDecorator(const Rml::String& /*name*/,
	const Rml::PropertyDictionary& properties, const Rml::DecoratorInstancerInterface& /*instancer_interface*/)
{
	const Rml::Property* path = properties.GetProperty(path_id);
	ShaderValues values;
	if (path == nullptr || !LoadSource(path, values))
		return nullptr;
	ReadValues(properties, color_ids, param_ids, values);
	return Rml::MakeShared<GameShaderDecorator>(std::move(values));
}

GameShaderFilterInstancer::GameShaderFilterInstancer()
{
	Rml::String names = "path";
	path_id = RegisterProperty("path", "").AddParser("string").GetId();
	for (int i = 0; i < GameShaderColors; i++) {
		const Rml::String name = "color" + std::to_string(i);
		color_ids[i] = RegisterProperty(name, "transparent").AddParser("color").GetId();
		names += ", " + name;
	}
	for (int i = 0; i < GameShaderParams; i++) {
		const Rml::String name = "param" + std::to_string(i);
		param_ids[i] = RegisterProperty(name, "0").AddParser("number").GetId();
		names += ", " + name;
	}
	// `barrel kx ky`: the keyword, then its two numbers; values fall through to the first
	// property that parses them, so a keyword after fewer than eight numbers is still found.
	barrel_id = RegisterProperty("barrel", "none").AddParser("keyword", "none, barrel").GetId();
	barrel_x_id = RegisterProperty("barrel-x", "0").AddParser("number").GetId();
	barrel_y_id = RegisterProperty("barrel-y", "0").AddParser("number").GetId();
	blur_id = RegisterProperty("blur", "0px").AddParser("length").GetId();
	RegisterShorthand("filter", names + ", barrel, barrel-x, barrel-y, blur", Rml::ShorthandType::FallThrough);
}

bool GameShaderFilterInstancer::Barrel(const Rml::PropertyDictionary& properties, Rml::Vector2f& k) const
{
	const Rml::Property* keyword = properties.GetProperty(barrel_id);
	if (keyword == nullptr || keyword->Get<int>() != 1)
		return false;
	const Rml::Property* x = properties.GetProperty(barrel_x_id);
	const Rml::Property* y = properties.GetProperty(barrel_y_id);
	k = Rml::Vector2f(x ? x->Get<float>() : 0.0f, y ? y->Get<float>() : 0.0f);
	// Past -1 the formula folds the picture over itself; nothing maps back.
	k.x = std::max(k.x, -0.9f);
	k.y = std::max(k.y, -0.9f);
	return true;
}

Rml::SharedPtr<Rml::Filter> GameShaderFilterInstancer::InstanceFilter(const Rml::String& /*name*/,
	const Rml::PropertyDictionary& properties)
{
	const Rml::Property* path = properties.GetProperty(path_id);
	ShaderValues values;
	if (path == nullptr || !LoadSource(path, values))
		return nullptr;
	ReadValues(properties, color_ids, param_ids, values);
	const Rml::Property* blur = properties.GetProperty(blur_id);
	Rml::Vector2f barrel;
	const bool has_barrel = Barrel(properties, barrel);
	return Rml::MakeShared<GameShaderFilter>(std::move(values), blur ? blur->GetNumericValue() : Rml::NumericValue(),
		has_barrel, barrel);
}

Rml::Vector2f MapPointerThroughFilters(const Rml::Context* context, Rml::Vector2f point)
{
	if (barrel_elements.empty() || !filter_instancer)
		return point;

	struct Bend {
		Rml::Element* element;
		int depth;
		Rml::Vector2f k;
	};
	std::vector<Bend> bends;
	auto barrel_of = [](Rml::Element* element, Rml::Vector2f& k) {
		// The element's `filter` now, not when it was compiled: a class change may have taken it off.
		const Rml::Property* property = element->GetProperty(Rml::PropertyId::Filter);
		if (property == nullptr || property->unit != Rml::Unit::FILTER)
			return false;
		const Rml::FiltersPtr& filters = property->value.GetReference<Rml::FiltersPtr>();
		if (!filters)
			return false;
		for (const Rml::FilterDeclaration& declaration: filters->list) {
			if (declaration.instancer == filter_instancer.get() && filter_instancer->Barrel(declaration.properties, k))
				return true;
		}
		return false;
	};
	barrel_elements.erase(std::remove_if(barrel_elements.begin(), barrel_elements.end(), [&](const auto& observed) {
		Rml::Element* element = observed.get();
		Rml::Vector2f k;
		if (element == nullptr || !barrel_of(element, k))
			return true;
		if (element->GetContext() == context && element->IsVisible(true)) {
			int depth = 0;
			for (const Rml::Element* parent = element->GetParentNode(); parent != nullptr; parent = parent->GetParentNode())
				depth++;
			bends.push_back({element, depth, k});
		}
		return false;
	}), barrel_elements.end());

	// An outer element's picture holds the inner one's: bend through the outer first.
	std::stable_sort(bends.begin(), bends.end(), [](const Bend& a, const Bend& b) { return a.depth < b.depth; });
	for (const Bend& bend: bends) {
		const Rml::Vector2f origin = bend.element->GetAbsoluteOffset(Rml::BoxArea::Border);
		const Rml::Vector2f size = bend.element->GetBox().GetSize(Rml::BoxArea::Border);
		const Rml::Vector2f local = point - origin;
		if (local.x < 0.0f || local.y < 0.0f || local.x > size.x || local.y > size.y)
			continue;
		point = origin + BarrelSource(local, size, bend.k);
	}
	return point;
}

void RegisterGameShaders()
{
	if (!decorator_instancer)
		decorator_instancer = std::make_unique<GameShaderDecoratorInstancer>();
	if (!filter_instancer)
		filter_instancer = std::make_unique<GameShaderFilterInstancer>();
	Rml::Factory::RegisterDecoratorInstancer("glsl", decorator_instancer.get());
	Rml::Factory::RegisterFilterInstancer("glsl", filter_instancer.get());
}

void ReleaseGameShaders()
{
	barrel_elements.clear();
	decorator_instancer.reset();
	filter_instancer.reset();
}

} // namespace RmlGui
