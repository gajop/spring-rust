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

#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/StyleSheetTypes.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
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
		dict.emplace("element", Rml::Variant(static_cast<void*>(element)));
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

// The compiled filters that bend their element's picture. RmlUi makes a filter for each element and
// destroys it with the element or when its style changes, so an entry lives as long as its filter.
// An element's entries are in the order its filters are applied.
struct Barrel {
	const Rml::Filter* filter;
	Rml::Element* element;
	Rml::Vector2f k;
};
std::vector<Barrel> barrels;

class GameShaderFilter : public Rml::Filter {
public:
	GameShaderFilter(ShaderValues&& values, Rml::NumericValue blur, bool has_barrel, Rml::Vector2f barrel,
		const Rml::PropertyDictionary* declaration)
		: values(std::move(values)), blur(blur), has_barrel(has_barrel), barrel(barrel), declaration(declaration) {}
	~GameShaderFilter() override { ForgetBarrel(); }

	Rml::CompiledFilter CompileFilter(Rml::Element* element) const override
	{
		if (declaration != nullptr) {
			backdrop = !InFilterProperty(element);
			declaration = nullptr;
		}
		Rml::Dictionary dict = ShaderDictionary(values);
		dict.emplace("blur", Rml::Variant(Blur(element)));
		dict.emplace("dp", Rml::Variant(DensityRatio(element)));
		dict.emplace("barrel", Rml::Variant(has_barrel ? barrel : Rml::Vector2f(0.0f)));
		dict.emplace("backdrop", Rml::Variant(backdrop));
		// The shader's u_rect is the element's border box (not the region the filter draws, which
		// a blur or the screen's edge changes), so its picture and the bent pointer agree.
		dict.emplace("element", Rml::Variant(static_cast<void*>(element)));
		Rml::CompiledFilter compiled = element->GetRenderManager()->CompileFilter("glsl", dict);
		ForgetBarrel();
		if (compiled && has_barrel && !backdrop)
			barrels.push_back({this, element, barrel});
		return compiled;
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

	// RmlUi does not say which property a filter is made for; its declaration is in one of them.
	bool InFilterProperty(Rml::Element* element) const
	{
		const Rml::Property* property = element->GetLocalProperty(Rml::PropertyId::Filter);
		if (property == nullptr || property->unit != Rml::Unit::FILTER)
			return false;
		const Rml::FiltersPtr& filters = property->value.GetReference<Rml::FiltersPtr>();
		return filters && std::any_of(filters->list.begin(), filters->list.end(),
			[this](const Rml::FilterDeclaration& other) { return &other.properties == declaration; });
	}

	void ForgetBarrel() const
	{
		std::erase_if(barrels, [this](const Barrel& entry) { return entry.filter == this; });
	}

	ShaderValues values;
	Rml::NumericValue blur;
	bool has_barrel;
	Rml::Vector2f barrel;
	// Where it was declared, until it is first compiled (right after it is made): `backdrop` from then on.
	mutable const Rml::PropertyDictionary* declaration;
	mutable bool backdrop = false;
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
		has_barrel, barrel, &properties);
}

namespace {

bool HasBarrel(const Rml::Element* element)
{
	return std::any_of(barrels.begin(), barrels.end(), [element](const Barrel& entry) { return entry.element == element; });
}

// The element around this one, or with `self` this one, whose picture is bent; null if none is.
const Rml::Element* BentAround(const Rml::Element* element, bool self)
{
	if (!self)
		element = element->GetParentNode();
	while (element != nullptr && !HasBarrel(element))
		element = element->GetParentNode();
	return element;
}

bool IsInside(const Rml::Element* element, const Rml::Element* ancestor)
{
	while (element != nullptr && element != ancestor)
		element = element->GetParentNode();
	return element != nullptr;
}

// Where an element is drawn among the others under `ancestor`, which holds it: first by `layer`, then
// by z-index, then in document order. RmlUi's own order (Element::AddToStackingContext) as far as
// it matters here, where one of the two compared has a filter: what is neither positioned nor a
// stacking context of its own lies under what is, so its order among its like is left out.
struct DrawOrder {
	int layer = 1; // 0 under the flow (z-index below 0), 1 the flow, 2 positioned, 3 z-index above 0
	float z = 0.0f;
	const Rml::Element* branch = nullptr; // the child of `ancestor` it is in
};

bool HasStackingContext(const Rml::Element* element)
{
	const auto& style = element->GetComputedValues();
	return style.z_index().type != Rml::Style::ZIndex::Auto || style.has_filter() || style.has_backdrop_filter() || style.has_mask_image() ||
		element->GetOwnerDocument() == element;
}

DrawOrder DrawOrderUnder(const Rml::Element* element, const Rml::Element* ancestor)
{
	DrawOrder order;
	// The outermost stacking context decides for all in it; without one, being in a positioned element.
	for (; element != ancestor; element = element->GetParentNode()) {
		order.branch = element;
		if (HasStackingContext(element)) {
			order.z = element->GetZIndex();
			order.layer = order.z < 0.0f ? 0 : order.z > 0.0f ? 3 : 2;
		} else if (element->GetComputedValues().position() != Rml::Style::Position::Static && order.layer == 1) {
			order.layer = 2;
		}
	}
	return order;
}

// Whether `a` is drawn over `b`, which is not inside it.
bool DrawnOver(const Rml::Element* a, const Rml::Element* b)
{
	const Rml::Element* both = b;
	while (both != nullptr && !IsInside(a, both))
		both = both->GetParentNode();
	if (both == nullptr)
		return false;
	const DrawOrder over = DrawOrderUnder(a, both);
	if (both == b) // inside it: over it, unless sent behind it
		return over.layer > 0 || HasStackingContext(b);
	const DrawOrder under = DrawOrderUnder(b, both);
	if (over.layer != under.layer)
		return over.layer > under.layer;
	if (over.z != under.z)
		return over.z > under.z;
	for (int i = 0; i < both->GetNumChildren(); i++) {
		const Rml::Element* child = both->GetChild(i);
		if (child == over.branch || child == under.branch)
			return child == under.branch;
	}
	return false;
}

bool Covers(Rml::Element* element, Rml::Vector2f point)
{
	const Rml::Vector2f local = point - element->GetAbsoluteOffset(Rml::BoxArea::Border);
	const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);
	return local.x >= 0.0f && local.y >= 0.0f && local.x <= size.x && local.y <= size.y;
}

// The point of the element's content that shows at `point` of its picture, through all its barrels:
// the last filter drew the picture, from what the one before it drew.
Rml::Vector2f Bend(Rml::Element* element, Rml::Vector2f point)
{
	const Rml::Vector2f origin = element->GetAbsoluteOffset(Rml::BoxArea::Border);
	const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);
	for (auto entry = barrels.rbegin(); entry != barrels.rend(); ++entry) {
		if (entry->element == element)
			point = origin + BarrelSource(point - origin, size, entry->k);
	}
	return point;
}

} // namespace

Rml::Rectanglei BarrelReads(Rml::Rectanglei region, Rml::Vector2f origin, Rml::Vector2f size, Rml::Vector2f k)
{
	if (size.x <= 0.0f || size.y <= 0.0f)
		return region;
	// In -1..1 across the box, as BarrelSource: each axis is scaled by a factor between those of the
	// box's middle and of the region's furthest point from it.
	const Rml::Vector2f low = (Rml::Vector2f(region.p0) - origin) / size * 2.0f - Rml::Vector2f(1.0f);
	const Rml::Vector2f high = (Rml::Vector2f(region.p1) - origin) / size * 2.0f - Rml::Vector2f(1.0f);
	const float far_x = std::max(std::abs(low.x), std::abs(high.x));
	const float far_y = std::max(std::abs(low.y), std::abs(high.y));
	const float r2 = far_x * far_x + far_y * far_y;
	const auto axis = [r2](float lo, float hi, float k, float origin, float size, int& out_lo, int& out_hi) {
		const float middle = 1.0f / (1.0f + k);
		const float edge = (1.0f + k * r2) / (1.0f + k);
		const auto [least, most] = std::minmax({lo * middle, lo * edge, hi * middle, hi * edge});
		// One more pixel for the shader's own filtering between pixels.
		out_lo = std::min(out_lo, int(std::floor(origin + (least * 0.5f + 0.5f) * size)) - 1);
		out_hi = std::max(out_hi, int(std::ceil(origin + (most * 0.5f + 0.5f) * size)) + 1);
	};
	axis(low.x, high.x, k.x, origin.x, size.x, region.p0.x, region.p1.x);
	axis(low.y, high.y, k.y, origin.y, size.y, region.p0.y, region.p1.y);
	return region;
}

Rml::Vector2f PointerInside(const Rml::Element* element, bool in_own_picture, Rml::Vector2f point)
{
	if (barrels.empty())
		return point;
	const Rml::Element* bent = BentAround(element, in_own_picture);
	if (bent == nullptr)
		return point;
	point = PointerInside(bent, false, point);
	const auto entry = std::find_if(barrels.begin(), barrels.end(), [bent](const Barrel& entry) { return entry.element == bent; });
	return Covers(entry->element, point) ? Bend(entry->element, point) : point;
}

Rml::Vector2f MapPointerThroughFilters(const Rml::Context* context, Rml::Vector2f point)
{
	if (barrels.empty())
		return point;

	// Inward, one bent picture at a time: `around` is the one the point is in so far.
	const Rml::Element* around = nullptr;
	while (true) {
		const Rml::Element* top = context->GetElementAtPoint(point);
		Rml::Element* next = nullptr;
		Rml::Element* through = nullptr;
		for (const Barrel& entry: barrels) {
			Rml::Element* element = entry.element;
			if (element->GetContext() != context || BentAround(element, false) != around || !element->IsVisible(true) ||
				!Covers(element, point))
				continue;
			if (top != nullptr && IsInside(top, element)) {
				next = element;
				continue;
			}
			// An element that lets the pointer through (`pointer-events: none`) and is drawn over
			// `top` has the pointer only where its picture shows one that does not.
			if ((top == nullptr || DrawnOver(element, top)) && (through == nullptr || DrawnOver(element, through))) {
				const Rml::Element* shown = context->GetElementAtPoint(Bend(element, point));
				if (shown != nullptr && IsInside(shown, element))
					through = element;
			}
		}
		if (through != nullptr)
			next = through;
		if (next == nullptr)
			return point;

		const Rml::Vector2f bent = Bend(next, point);
		// Something drawn over the picture where the bent point lies, beside the pointer: there is no
		// point that reaches the picture's content, and the one under the pointer is nearest to it.
		const Rml::Element* hit = context->GetElementAtPoint(bent);
		if (hit != nullptr && !IsInside(hit, next) && !IsInside(next, hit) && !DrawnOver(next, hit))
			return point;
		point = bent;
		around = next;
	}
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
	barrels.clear();
	decorator_instancer.reset();
	filter_instancer.reset();
}

} // namespace RmlGui
