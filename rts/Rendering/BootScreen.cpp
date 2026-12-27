/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "BootScreen.h"

#include "System/Config/ConfigHandler.h"

#ifndef HEADLESS
#include "Rendering/GL/myGL.h"
#include "System/FileSystem/FileSystem.h"
#include "System/Log/ILog.h"
#include "System/Misc/SpringTime.h"
#include "System/Platform/Misc.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#endif

CONFIG(std::string, BootScreen).defaultValue("").description("Directory (absolute, or from where the engine is started) with the pictures and shader (picture*.dds, boot.glsl) shown from the moment the window opens until the menu or loading screen is drawn. Empty: none.");

#ifdef HEADLESS

namespace BootScreen {
	void Next() {}
	bool Draw(float&) { return false; }
	void EndDraw() {}
}

#else

// What is shown: a picture of the directory, the game's shader and the time since the showing
// began. The boot screen's own window draws it, and so does a loading screen that asks (Draw), on
// every platform.
namespace {
	const char* const VERTEX = R"(#version 330
void main() {
	vec2 corner = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
	gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}
)";
	// What a game's boot.glsl can use. `picture` fills the window and keeps its shape; the point
	// is in the window, 0..1 from its top left.
	const char* const HEADER = R"(#version 330
uniform float u_time;          // seconds since this showing began
uniform vec2 u_size;           // the window, pixels
uniform vec2 u_picture_size;   // 0 without a picture
uniform sampler2D u_picture;
out vec4 finalColor;
uniform vec2 u_origin;         // its lower left corner, in the frame drawn into
vec2 point() { return vec2(gl_FragCoord.x - u_origin.x, u_size.y - gl_FragCoord.y + u_origin.y) / u_size; }
vec4 picture(vec2 at) {
	if (u_picture_size.x <= 0.0) return vec4(vec3(0.03, 0.05, 0.09) * (1.3 - length(at - 0.5)), 1.0);
	float window = u_size.x / u_size.y, image = u_picture_size.x / u_picture_size.y;
	vec2 fill = (window > image) ? vec2(1.0, image / window) : vec2(window / image, 1.0);
	return texture(u_picture, (at - 0.5) * fill + 0.5);
}
#define main game_main
#line 1
)";
	// The fades: what was on the window before, or what comes after, over the game's picture.
	const char* const FOOTER = R"(
#undef main
uniform sampler2D u_cover;
uniform float u_covered;
void main() {
	game_main();
	finalColor = vec4(mix(finalColor.rgb, texture(u_cover, gl_FragCoord.xy / u_size).rgb, u_covered), 1.0);
}
)";
	const char* const PLAIN = R"(
void main() {
	float breath = 0.5 - 0.5 * cos(u_time * 2.6);
	finalColor = vec4(picture(point()).rgb * mix(0.6, 1.0, breath), 1.0);
}
)";

	struct Scene {
		std::string directory;
		std::string picture; // this showing's, a file there; empty without any
		std::atomic<std::int64_t> began{0}; // when u_time was 0, in microseconds of spring_gettime
		bool taken = false; // the window's back buffer holds this scene, drawn by the game
	};
	// Never destroyed, as the window's state below, whose thread reads it.
	Scene& scene = *new Scene;

	float SecondsSinceBegan(spring_time now)
	{
		return static_cast<float>((now.toMicroSecsi() - scene.began.load(std::memory_order_relaxed)) * 1e-6);
	}

	// Main thread, before anything draws.
	void FindScene()
	{
		scene.directory = configHandler->GetString("BootScreen");
		// The engine leaves the directory it was started in before this.
		if (!scene.directory.empty() && !FileSystem::IsAbsolutePath(scene.directory))
			scene.directory = Platform::GetOrigCWD() + scene.directory;
	}

	std::string ReadFile(const std::string& name)
	{
		std::ifstream file(std::filesystem::path(scene.directory) / name, std::ios::binary);
		return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
	}

	// One of the directory's pictures by chance, another than the last. Main thread.
	void ChoosePicture()
	{
		scene.began = spring_gettime().toMicroSecsi();
		if (scene.directory.empty())
			return;
		std::vector<std::string> names;
		std::error_code error;
		for (std::filesystem::directory_iterator i(scene.directory, error), end; !error && i != end; i.increment(error)) {
			const std::string name = i->path().filename().string();
			if (name.starts_with("picture") && name.ends_with(".dds") && name != scene.picture)
				names.push_back(name);
		}
		if (names.empty())
			return;
		std::sort(names.begin(), names.end());
		// The engine's own random numbers are not seeded yet at the first.
		scene.picture = names[std::chrono::system_clock::now().time_since_epoch() / std::chrono::microseconds(1) / 7 % names.size()];
	}

	// This showing's picture, as a compressed texture takes it.
	struct Picture {
		std::string data;
		GLenum format = 0; // 0: none
		size_t x = 0, y = 0, start = 0, bytes = 0;
	};

	Picture ReadPicture()
	{
		Picture picture;
		if (scene.picture.empty())
			return picture;
		picture.data = ReadFile(scene.picture);
		const std::string& data = picture.data;

		const auto word = [&](size_t at) { std::uint32_t w = 0; std::memcpy(&w, data.data() + at, 4); return w; };
		constexpr std::uint32_t DX10 = 0x30315844, DXT1 = 0x31545844;
		size_t block = 16;
		picture.start = 128;
		if (data.size() > 148 && data.compare(0, 4, "DDS ") == 0) {
			if (word(84) == DXT1) {
				picture.format = GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
				block = 8;
			} else if (word(84) == DX10 && (word(128) == 98 || word(128) == 99)) {
				picture.format = GL_COMPRESSED_RGBA_BPTC_UNORM;
				picture.start = 148;
			}
		}
		if (picture.format != 0) {
			picture.y = word(12);
			picture.x = word(16);
		}
		picture.bytes = ((picture.x + 3) / 4) * ((picture.y + 3) / 4) * block;
		if (picture.x == 0 || picture.y == 0 || picture.x > 16384 || picture.y > 16384 || data.size() < picture.start + picture.bytes) {
			LOG_L(L_WARNING, "[BootScreen] %s/%s is not a BC1 or BC7 picture", scene.directory.c_str(), scene.picture.c_str());
			return {};
		}
		return picture;
	}

	// The scene in the engine's own context, for Draw.
	struct Drawn {
		std::string picture; // the one uploaded
		GLuint program = 0, texture = 0;
		GLint x = 0, y = 0;
		bool failed = false;
	};
	Drawn drawn;

	GLuint LinkScene(const std::string& body)
	{
		const std::string fragment = HEADER + body + "\n#undef main\nvoid main() { game_main(); finalColor.a = 1.0; }\n";
		const GLuint program = glCreateProgram();
		GLuint last = 0;
		for (const auto& [kind, text]: {std::pair{GL_VERTEX_SHADER, VERTEX}, std::pair{GL_FRAGMENT_SHADER, fragment.c_str()}}) {
			last = glCreateShader(kind);
			glShaderSource(last, 1, &text, nullptr);
			glCompileShader(last);
			glAttachShader(program, last);
			glDeleteShader(last); // with the program
		}
		glLinkProgram(program);
		GLint linked = 0;
		glGetProgramiv(program, GL_LINK_STATUS, &linked);
		if (linked != 0)
			return program;
		char log[1024] = {0};
		glGetShaderInfoLog(last, sizeof(log) - 1, nullptr, log);
		LOG_L(L_WARNING, "[BootScreen] the shader does not compile in the game's window: %s", log);
		glDeleteProgram(program);
		return 0;
	}

	// The program and this showing's picture, made at the first draw. Texture unit 0 is active.
	bool PrepareDrawn()
	{
		if (drawn.failed)
			return false;
		if (drawn.program == 0) {
			const std::string own = ReadFile("boot.glsl");
			if (!own.empty())
				drawn.program = LinkScene(own);
			if (drawn.program == 0)
				drawn.program = LinkScene(PLAIN);
			if (drawn.program == 0) {
				drawn.failed = true;
				return false;
			}
			glUseProgram(drawn.program);
			glUniform1i(glGetUniformLocation(drawn.program, "u_picture"), 0);
		}
		if (drawn.texture != 0 && drawn.picture == scene.picture)
			return drawn.x != 0;

		const Picture picture = ReadPicture();
		if (drawn.texture == 0)
			glGenTextures(1, &drawn.texture);
		drawn.picture = scene.picture;
		drawn.x = drawn.y = 0; // until it is uploaded: without its ship the game shows its own
		if (picture.format == 0)
			return false;
		glBindTexture(GL_TEXTURE_2D, drawn.texture);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		GLint unpackBuffer = 0;
		glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer);
		glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
		// an earlier error is not this picture's (bounded: a lost context reports one for ever)
		for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; i++) {}
		glCompressedTexImage2D(GL_TEXTURE_2D, 0, picture.format, picture.x, picture.y, 0, picture.bytes, picture.data.data() + picture.start);
		const GLenum error = glGetError();
		glBindBuffer(GL_PIXEL_UNPACK_BUFFER, unpackBuffer);
		if (error != GL_NO_ERROR) {
			LOG_L(L_WARNING, "[BootScreen] %s cannot be drawn in the game's window: error 0x%x", scene.picture.c_str(), error);
			return false;
		}
		drawn.x = picture.x;
		drawn.y = picture.y;
		LOG("[BootScreen] the game draws %s", scene.picture.c_str());
		return true;
	}
}

namespace BootScreen {
	bool Draw(float& seconds)
	{
		if (scene.picture.empty())
			return false;

		GLint program = 0, unit = 0, texture = 0, vertices = 0, viewport[4] = {0};
		glGetIntegerv(GL_CURRENT_PROGRAM, &program);
		glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
		glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertices);
		glGetIntegerv(GL_VIEWPORT, viewport);
		glActiveTexture(GL_TEXTURE0);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);

		const bool ready = PrepareDrawn();
		if (ready) {
			constexpr GLenum OFF[] = {GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE, GL_SCISSOR_TEST};
			GLboolean enabled[std::size(OFF)];
			GLint polygonMode[2] = {GL_FILL, GL_FILL};
			glGetIntegerv(GL_POLYGON_MODE, polygonMode);
			for (size_t i = 0; i < std::size(OFF); i++) {
				enabled[i] = glIsEnabled(OFF[i]);
				glDisable(OFF[i]);
			}
			glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

			seconds = SecondsSinceBegan(spring_gettime());
			glUseProgram(drawn.program);
			glBindTexture(GL_TEXTURE_2D, drawn.texture);
			glUniform1f(glGetUniformLocation(drawn.program, "u_time"), seconds);
			glUniform2f(glGetUniformLocation(drawn.program, "u_size"), viewport[2], viewport[3]);
			glUniform2f(glGetUniformLocation(drawn.program, "u_origin"), viewport[0], viewport[1]);
			glUniform2f(glGetUniformLocation(drawn.program, "u_picture_size"), drawn.x, drawn.y);
			// made anew: the contexts that load and draw a game share no vertex arrays
			GLuint none = 0;
			glGenVertexArrays(1, &none);
			glBindVertexArray(none);
			glDrawArrays(GL_TRIANGLES, 0, 3);
			glBindVertexArray(vertices);
			glDeleteVertexArrays(1, &none);

			glPolygonMode(GL_FRONT_AND_BACK, polygonMode[0]);
			for (size_t i = 0; i < std::size(OFF); i++) {
				if (enabled[i])
					glEnable(OFF[i]);
			}
			scene.taken = true;
		}

		glBindTexture(GL_TEXTURE_2D, texture);
		glActiveTexture(unit);
		glUseProgram(program);
		return ready;
	}

	void EndDraw()
	{
		if (drawn.program != 0)
			glDeleteProgram(drawn.program);
		if (drawn.texture != 0)
			glDeleteTextures(1, &drawn.texture);
		drawn = {};
		scene.taken = false;
	}
}

#endif

#if defined(HEADLESS) || defined(_WIN32) || defined(__APPLE__)

namespace BootScreen {
#ifdef HEADLESS
	void Start() {}
#else
	void Start()
	{
		FindScene();
		ChoosePicture();
	}
	void Next() { ChoosePicture(); }
#endif
	void WaitForPicture() {}
	void Attach(SDL_Window*) {}
	bool Available() { return false; }
	void Show() {}
	bool Active() { return false; }
	void Finish() {}
	void Retire() {}
#ifdef HEADLESS
	void Kill() {}
#else
	void Kill() { drawn = {}; } // its context goes
#endif
}

#else

#include "System/Platform/Threading.h"

#include <SDL.h>
#include <SDL_syswm.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <dlfcn.h>

#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <type_traits>

namespace {
	constexpr auto FIRST_PICTURE_LIMIT = std::chrono::milliseconds(300);
	constexpr unsigned long NIGHT = 0x02040a; // the window before its first picture
	constexpr auto FRAME_INTERVAL = std::chrono::milliseconds(12);
	constexpr float FADE_IN = 0.35f, FADE_OUT = 0.45f; // seconds

	// The engine's GL entry points are loaded with its own context, after this one draws.
	#define BOOT_GL(X) \
		X(PFNGLCREATESHADERPROC, glCreateShader) X(PFNGLSHADERSOURCEPROC, glShaderSource) \
		X(PFNGLCOMPILESHADERPROC, glCompileShader) X(PFNGLCREATEPROGRAMPROC, glCreateProgram) \
		X(PFNGLATTACHSHADERPROC, glAttachShader) X(PFNGLLINKPROGRAMPROC, glLinkProgram) \
		X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) \
		X(PFNGLDELETESHADERPROC, glDeleteShader) X(PFNGLDELETEPROGRAMPROC, glDeleteProgram) \
		X(PFNGLUSEPROGRAMPROC, glUseProgram) X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation) \
		X(PFNGLUNIFORM1FPROC, glUniform1f) X(PFNGLUNIFORM2FPROC, glUniform2f) \
		X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray) \
		X(PFNGLGENTEXTURESPROC, glGenTextures) X(PFNGLBINDTEXTUREPROC, glBindTexture) \
		X(PFNGLTEXPARAMETERIPROC, glTexParameteri) X(PFNGLCOMPRESSEDTEXIMAGE2DPROC, glCompressedTexImage2D) \
		X(PFNGLVIEWPORTPROC, glViewport) X(PFNGLDRAWARRAYSPROC, glDrawArrays) \
		X(PFNGLACTIVETEXTUREPROC, glActiveTexture) X(PFNGLTEXIMAGE2DPROC, glTexImage2D) \
		X(PFNGLUNIFORM1IPROC, glUniform1i) X(PFNGLGETERRORPROC, glGetError) X(PFNGLFINISHPROC, glFinish)

	struct Api {
		#define DECLARE(type, name) type name##_ = nullptr;
		BOOT_GL(DECLARE)
		#undef DECLARE

		// GLX, without its header: that one brings a GL header at odds with the engine's
		void* (*glXGetProcAddress)(const char*) = nullptr;
		void** (*glXChooseFBConfig)(Display*, int, const int*, int*) = nullptr;
		XVisualInfo* (*glXGetVisualFromFBConfig)(Display*, void*) = nullptr;
		void* (*glXCreateContextAttribs)(Display*, void*, void*, int, const int*) = nullptr;
		int (*glXMakeCurrent)(Display*, unsigned long, void*) = nullptr;
		void (*glXSwapBuffers)(Display*, unsigned long) = nullptr;
		void (*glXDestroyContext)(Display*, void*) = nullptr;
		const char* (*glXGetClientString)(Display*, int) = nullptr;
		void (*glXSwapInterval)(Display*, unsigned long, int) = nullptr; // optional

		bool LoadWindowSystem()
		{
			void* library = dlopen("libGL.so.1", RTLD_LAZY | RTLD_LOCAL);
			if (library == nullptr)
				return false;
			const auto find = [&](auto& f, const char* name) {
				f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(library, name));
				return f != nullptr;
			};
			if (!find(glXGetProcAddress, "glXGetProcAddressARB") || !find(glXChooseFBConfig, "glXChooseFBConfig") ||
				!find(glXGetVisualFromFBConfig, "glXGetVisualFromFBConfig") || !find(glXMakeCurrent, "glXMakeCurrent") ||
				!find(glXSwapBuffers, "glXSwapBuffers") || !find(glXDestroyContext, "glXDestroyContext") ||
				!find(glXGetClientString, "glXGetClientString"))
				return false;
			glXCreateContextAttribs = reinterpret_cast<decltype(glXCreateContextAttribs)>(glXGetProcAddress("glXCreateContextAttribsARB"));
			glXSwapInterval = reinterpret_cast<decltype(glXSwapInterval)>(glXGetProcAddress("glXSwapIntervalEXT"));
			return glXCreateContextAttribs != nullptr;
		}

		bool Load()
		{
			bool all = true;
			#define LOAD(type, name) all &= ((name##_ = reinterpret_cast<type>(glXGetProcAddress(#name))) != nullptr);
			BOOT_GL(LOAD)
			#undef LOAD
			return all;
		}
	};

	struct Screen {
		int x = 0, y = 0, width = 0, height = 0; // on the desktop, until there is a parent

		std::thread thread;
		std::atomic<Window> parent{0}; // the engine's window, once it exists
		SDL_Window* engineWindow = nullptr; // the same, for the main thread
		std::atomic<bool> stop{false}, running{false};
		std::atomic<bool> drawn{false}; // a frame of this showing is on screen
		std::atomic<bool> fade{false}; // to the frame in `cover`
		std::atomic<bool> cut{false}; // no fade: the game draws this same scene now, at this time
		std::atomic<bool> faded{false}; // and it is all that shows
		std::atomic<bool> failed{false}; // nothing to show, now or later
		bool usable = false, active = false, ending = false; // main thread only

		// A frame of the engine's window, bottom row first; empty for darkness. The thread reads
		// it as it starts and once `fade` is set, the main thread writes it before either.
		std::vector<std::uint32_t> cover;
		int coverX = 0, coverY = 0;

		std::mutex mutex;
		std::condition_variable changed;
		bool settled = false; // the first picture is shown, or never will be

		// The thread's own, kept from one showing to the next: nothing here is shared with SDL
		// or the engine's context.
		std::atomic<Display*> display{nullptr}; // read by OnXError on any thread
		std::atomic<bool> xError{false};
		void* config = nullptr;
		XVisualInfo* visual = nullptr;
		Colormap colours = 0;
		Window window = 0;
		void* context = nullptr;
		Api gl;
		GLuint program = 0;
		GLuint pictureTexture = 0, coverTexture = 0;
		GLint time = -1, size = -1, pictureSize = -1, covered = -1;
		int pictureX = 0, pictureY = 0;

		// where the time to the first picture went, for the log
		spring_time mapped, ready, uploaded;
	};
	// Never destroyed: an exit that skips Kill leaves the thread running.
	Screen& screen = *new Screen;

	// Such an exit gives the thread a moment to end, and does not hang on one stuck in the driver.
	void OnExit()
	{
		screen.stop = true;
		for (int i = 0; i < 100 && screen.running; i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}

	XErrorHandler otherErrors = nullptr;

	// Xlib's own handler ends the process. An error here only costs the picture.
	int OnXError(Display* display, XErrorEvent* event)
	{
		if (display != screen.display)
			return (otherErrors != nullptr) ? otherErrors(display, event) : 0;
		screen.xError = true;
		return 0;
	}

	// Whether everything asked of the display so far went well.
	bool Sound()
	{
		XSync(screen.display, False);
		return !screen.xError;
	}

	void UploadPicture()
	{
		screen.pictureX = screen.pictureY = 0;
		const Picture picture = ReadPicture();
		if (picture.format == 0)
			return;

		const Api& gl = screen.gl;
		if (screen.pictureTexture == 0)
			gl.glGenTextures_(1, &screen.pictureTexture);
		gl.glBindTexture_(GL_TEXTURE_2D, screen.pictureTexture);
		gl.glTexParameteri_(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
		gl.glTexParameteri_(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		gl.glTexParameteri_(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		gl.glTexParameteri_(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		gl.glTexParameteri_(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		gl.glCompressedTexImage2D_(GL_TEXTURE_2D, 0, picture.format, picture.x, picture.y, 0, picture.bytes, picture.data.data() + picture.start);
		if (gl.glGetError_() == GL_NO_ERROR) {
			screen.pictureX = picture.x;
			screen.pictureY = picture.y;
		}
	}

	GLuint Program(const std::string& body)
	{
		const Api& gl = screen.gl;
		const std::string fragment = HEADER + body + FOOTER;
		const GLuint program = gl.glCreateProgram_();
		GLuint last = 0;
		for (const auto& [kind, text]: {std::pair{GL_VERTEX_SHADER, VERTEX}, std::pair{GL_FRAGMENT_SHADER, fragment.c_str()}}) {
			last = gl.glCreateShader_(kind);
			gl.glShaderSource_(last, 1, &text, nullptr);
			gl.glCompileShader_(last);
			gl.glAttachShader_(program, last);
		}
		gl.glLinkProgram_(program);
		GLint linked = 0;
		gl.glGetProgramiv_(program, GL_LINK_STATUS, &linked);
		if (linked != 0)
			return program;
		char log[1024] = {0};
		gl.glGetShaderInfoLog_(last, sizeof(log) - 1, nullptr, log);
		LOG_L(L_WARNING, "[BootScreen] the shader does not compile: %s", log);
		gl.glDeleteProgram_(program);
		return 0;
	}

	bool Connect()
	{
		if (screen.display != nullptr)
			return true;
		if (!screen.gl.LoadWindowSystem() || (screen.display = XOpenDisplay(nullptr)) == nullptr)
			return false;
		// VirtualGL stands in for GLX and gives a window a framebuffer of its own per context:
		// when one thread lets go of its context, the other's crashes.
		constexpr int VENDOR = 1;
		const char* vendor = screen.gl.glXGetClientString(screen.display, VENDOR);
		if (vendor != nullptr && std::strstr(vendor, "VirtualGL") != nullptr)
			return false;
		constexpr int WANTED[] = {0x8012 /*X_RENDERABLE*/, 1, 5 /*DOUBLEBUFFER*/, 1, 8, 8, 9, 8, 10, 8, 0};
		int count = 0;
		void** configs = screen.gl.glXChooseFBConfig(screen.display, DefaultScreen(screen.display.load()), WANTED, &count);
		if (configs == nullptr || count == 0)
			return false;
		// one without alpha: a compositor would show the desktop through it
		for (int i = 0; i < count && screen.visual == nullptr; i++) {
			XVisualInfo* visual = screen.gl.glXGetVisualFromFBConfig(screen.display, configs[i]);
			if (visual != nullptr && visual->depth == 24) {
				screen.visual = visual;
				screen.config = configs[i];
			} else if (visual != nullptr) {
				XFree(visual);
			}
		}
		XFree(configs);
		if (screen.visual == nullptr)
			return false;
		screen.colours = XCreateColormap(screen.display, DefaultRootWindow(screen.display.load()), screen.visual->visual, AllocNone);
		return true;
	}

	// The monitor a full-screen game opens on: the one its window position is on, else the first.
	void FillMonitor()
	{
		screen.width = DisplayWidth(screen.display.load(), DefaultScreen(screen.display.load()));
		screen.height = DisplayHeight(screen.display.load(), DefaultScreen(screen.display.load()));

		// XRRMonitorInfo; the library comes with SDL, the engine does not link it
		struct Monitor {
			Atom name;
			Bool primary, automatic;
			int outputCount, x, y, width, height, widthMm, heightMm;
			unsigned long* outputs;
		};
		void* library = dlopen("libXrandr.so.2", RTLD_LAZY | RTLD_LOCAL);
		if (library == nullptr)
			return;
		const auto get = reinterpret_cast<Monitor* (*)(Display*, Window, Bool, int*)>(dlsym(library, "XRRGetMonitors"));
		const auto release = reinterpret_cast<void (*)(Monitor*)>(dlsym(library, "XRRFreeMonitors"));
		if (get == nullptr || release == nullptr)
			return;
		int count = 0;
		Monitor* monitors = get(screen.display, DefaultRootWindow(screen.display.load()), True, &count);
		int best = 0;
		for (int i = 0; i < count; i++) {
			const auto& m = monitors[i];
			if (screen.x >= m.x && screen.x < m.x + m.width && screen.y >= m.y && screen.y < m.y + m.height)
				best = i;
		}
		if (count > 0) {
			screen.x = monitors[best].x;
			screen.y = monitors[best].y;
			screen.width = monitors[best].width;
			screen.height = monitors[best].height;
		}
		if (monitors != nullptr)
			release(monitors);
	}

	// Follows the size of the engine's window.
	void FollowParent(Window parent)
	{
		Window root = 0;
		int x = 0, y = 0;
		unsigned width = 0, height = 0, border = 0, depth = 0;
		if (XGetGeometry(screen.display, parent, &root, &x, &y, &width, &height, &border, &depth) == 0)
			return;
		if (int(width) == screen.width && int(height) == screen.height)
			return;
		screen.width = width;
		screen.height = height;
		if (screen.window != 0)
			XResizeWindow(screen.display, screen.window, width, height);
	}

	// Its own window: over the desktop until the engine has one, then inside that one. It takes
	// no input and no focus, and no window manager handles it.
	void OpenWindow(Window parent)
	{
		if (parent != 0)
			FollowParent(parent);
		else if (screen.width <= 0 || screen.height <= 0)
			FillMonitor();
		XSetWindowAttributes attributes = {};
		attributes.override_redirect = True;
		// Inside the engine's window it opens showing what is there, until its first frame.
		attributes.background_pixmap = None;
		attributes.background_pixel = NIGHT;
		attributes.border_pixel = 0;
		attributes.colormap = screen.colours;
		screen.window = XCreateWindow(screen.display, (parent != 0) ? parent : DefaultRootWindow(screen.display.load()),
			(parent != 0) ? 0 : screen.x, (parent != 0) ? 0 : screen.y, screen.width, screen.height, 0,
			screen.visual->depth, InputOutput, screen.visual->visual,
			CWOverrideRedirect | ((parent != 0) ? CWBackPixmap : CWBackPixel) | CWBorderPixel | CWColormap, &attributes);
		XMapRaised(screen.display, screen.window);
		XSync(screen.display, False);
	}

	// Darkness without a cover; also to let go of the last one's video memory.
	void UploadCover(bool dark)
	{
		constexpr std::uint32_t DARK = 0xff0a0402; // NIGHT, as RGBA bytes
		const Api& gl = screen.gl;
		gl.glActiveTexture_(GL_TEXTURE1);
		gl.glTexImage2D_(GL_TEXTURE_2D, 0, GL_RGBA8, dark ? 1 : screen.coverX, dark ? 1 : screen.coverY, 0,
			GL_RGBA, GL_UNSIGNED_BYTE, dark ? &DARK : screen.cover.data());
		gl.glActiveTexture_(GL_TEXTURE0);
	}

	// Main thread, the engine's context: what is in the window's front or back buffer.
	void Capture(GLenum buffer)
	{
		GLint framebuffer = 0, packBuffer = 0, readBuffer = 0, alignment = 4, rowLength = 0;
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &framebuffer);
		glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
		glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
		glGetIntegerv(GL_PACK_ROW_LENGTH, &rowLength);

		screen.cover.clear();
		int x = 0, y = 0;
		SDL_GL_GetDrawableSize(screen.engineWindow, &x, &y);
		if (x <= 0 || y <= 0)
			return;
		screen.cover.resize(size_t(x) * y);
		screen.coverX = x;
		screen.coverY = y;

		glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
		glGetIntegerv(GL_READ_BUFFER, &readBuffer);
		glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
		glPixelStorei(GL_PACK_ALIGNMENT, 4);
		glPixelStorei(GL_PACK_ROW_LENGTH, 0);
		glReadBuffer(buffer);
		glReadPixels(0, 0, x, y, GL_RGBA, GL_UNSIGNED_BYTE, screen.cover.data());

		glReadBuffer(readBuffer);
		glPixelStorei(GL_PACK_ALIGNMENT, alignment);
		glPixelStorei(GL_PACK_ROW_LENGTH, rowLength);
		glBindBuffer(GL_PIXEL_PACK_BUFFER, packBuffer);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
	}

	bool MakeProgram()
	{
		const Api& gl = screen.gl;
		GLuint vertices = 0;
		gl.glGenVertexArrays_(1, &vertices);
		gl.glBindVertexArray_(vertices);
		UploadPicture();
		screen.uploaded = spring_gettime();
		const std::string own = ReadFile("boot.glsl");
		if (!own.empty())
			screen.program = Program(own);
		if (screen.program == 0)
			screen.program = Program(PLAIN);
		if (screen.program == 0)
			return false;
		screen.time = gl.glGetUniformLocation_(screen.program, "u_time");
		screen.size = gl.glGetUniformLocation_(screen.program, "u_size");
		screen.pictureSize = gl.glGetUniformLocation_(screen.program, "u_picture_size");
		screen.covered = gl.glGetUniformLocation_(screen.program, "u_covered");
		gl.glUseProgram_(screen.program);
		gl.glUniform1i_(gl.glGetUniformLocation_(screen.program, "u_cover"), 1);
		gl.glActiveTexture_(GL_TEXTURE1);
		gl.glGenTextures_(1, &screen.coverTexture);
		gl.glBindTexture_(GL_TEXTURE_2D, screen.coverTexture);
		gl.glTexParameteri_(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
		gl.glTexParameteri_(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		gl.glTexParameteri_(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		gl.glTexParameteri_(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		gl.glTexParameteri_(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		gl.glActiveTexture_(GL_TEXTURE0);
		return true;
	}

	bool MakeCurrent()
	{
		if (screen.context != nullptr)
			return screen.program != 0 && screen.gl.glXMakeCurrent(screen.display, screen.window, screen.context) != 0;
		constexpr int VERSION[] = {0x2091, 3, 0x2092, 3, 0x9126 /*profile*/, 1 /*core*/, 0};
		screen.context = screen.gl.glXCreateContextAttribs(screen.display, screen.config, nullptr, True, VERSION);
		if (!Sound() || screen.context == nullptr || screen.gl.glXMakeCurrent(screen.display, screen.window, screen.context) == 0)
			return false;
		screen.ready = spring_gettime();
		return screen.gl.Load() && MakeProgram();
	}

	void Settle()
	{
		{
			std::lock_guard<std::mutex> lock(screen.mutex);
			screen.settled = true;
		}
		screen.changed.notify_all();
	}

	void Draw()
	{
		Threading::SetThreadName("boot-screen");
		const spring_time begun = spring_gettime();
		Window parent = screen.parent;
		bool drawing = Connect();
		const bool first = (screen.context == nullptr);
		if (drawing) {
			OpenWindow(parent);
			screen.mapped = spring_gettime();
			drawing = Sound() && MakeCurrent() && Sound();
			if (drawing && !first)
				UploadPicture();
			// The loop paces itself, and the main thread must never wait here for a hidden window's
			// vsync. Kept by the window, so for each showing's anew.
			if (drawing && screen.gl.glXSwapInterval != nullptr)
				screen.gl.glXSwapInterval(screen.display, screen.window, 0);
		}
		if (!drawing) {
			LOG("[BootScreen] none: no GLX window of its own here");
			screen.failed = true;
			Settle();
		}

		const Api& gl = screen.gl;
		if (drawing)
			UploadCover(screen.cover.empty());
		const spring_time shown = spring_gettime();
		if (drawing)
			scene.began = shown.toMicroSecsi();
		spring_time fading;
		bool leaving = false;
		spring_time last = begun;
		float longest = 0.0f;
		unsigned frames = 0;
		while (drawing && !screen.stop.load(std::memory_order_relaxed)) {
			if (screen.xError) {
				LOG_L(L_WARNING, "[BootScreen] ended by an error from the display");
				screen.failed = true;
				Settle();
				break;
			}
			if (const Window now = screen.parent; now != parent) {
				parent = now;
				XReparentWindow(screen.display, screen.window, parent, 0, 0);
				XMapRaised(screen.display, screen.window);
			}
			if (parent != 0)
				FollowParent(parent);
			const spring_time at = spring_gettime();
			// In to the end first: the fade out starts from the whole picture.
			float covered = 1.0f - std::min((at - shown).toSecsf() / FADE_IN, 1.0f);
			if (covered <= 0.0f && !leaving && screen.fade.load(std::memory_order_acquire)) {
				leaving = true;
				if (screen.cut)
					screen.faded = true;
				else
					UploadCover(screen.cover.empty());
				fading = spring_gettime();
			}
			if (leaving && !screen.cut)
				covered = std::clamp((at - fading).toSecsf() / FADE_OUT, 0.0f, 1.0f);
			gl.glViewport_(0, 0, screen.width, screen.height);
			gl.glUniform1f_(screen.time, SecondsSinceBegan(at));
			gl.glUniform1f_(screen.covered, covered * covered * (3.0f - 2.0f * covered));
			gl.glUniform2f_(screen.size, screen.width, screen.height);
			gl.glUniform2f_(screen.pictureSize, screen.pictureX, screen.pictureY);
			gl.glDrawArrays_(GL_TRIANGLES, 0, 3);
			gl.glXSwapBuffers(screen.display, screen.window);
			gl.glFinish_();
			const spring_time now = spring_gettime();
			if (frames++ > 0) {
				longest = std::max(longest, (now - last).toMilliSecsf());
			} else if (first) {
				LOG("[BootScreen] first picture at %.0f ms: window %.0f ms, context %.0f ms, picture %.0f ms, shader and draw %.0f ms",
					now.toMilliSecsf(), (screen.mapped - begun).toMilliSecsf(), (screen.ready - screen.mapped).toMilliSecsf(),
					(screen.uploaded - screen.ready).toMilliSecsf(), (now - screen.uploaded).toMilliSecsf());
				Settle();
			} else {
				LOG("[BootScreen] shown %.0f ms after it was asked for", (now - begun).toMilliSecsf());
			}
			screen.drawn = true;
			if (leaving && covered >= 1.0f)
				screen.faded = true;
			last = now;
			std::this_thread::sleep_for(FRAME_INTERVAL);
		}

		if (drawing && screen.coverTexture != 0) {
			UploadCover(true);
		}
		if (screen.context != nullptr)
			gl.glXMakeCurrent(screen.display, 0, nullptr);
		if (screen.window != 0) {
			XDestroyWindow(screen.display, screen.window);
			XSync(screen.display, False);
			screen.window = 0;
		}
		if (drawing) {
			LOG("[BootScreen] shown for %.0f ms: %u frames, longest gap %.0f ms",
				(spring_gettime() - begun).toMilliSecsf(), frames, longest);
		}
	}

	void Run()
	{
		Draw();
		screen.running = false;
	}

	// Main thread: at once, whatever it shows.
	void Close(std::vector<std::uint32_t>* keep = nullptr)
	{
		if (!screen.thread.joinable())
			return;
		screen.stop = true;
		screen.thread.join();
		screen.active = screen.ending = false;
		if (keep != nullptr)
			*keep = std::move(screen.cover);
		screen.cover = {};
		// do not try again at every match
		screen.usable = !screen.failed;
	}
}

namespace BootScreen {
	void Start()
	{
		FindScene();
		if (scene.directory.empty())
			return;
		ChoosePicture();
		// SDL picks X11 when there is a display, unless told otherwise.
		const char* driver = std::getenv("SDL_VIDEODRIVER");
		if (std::getenv("DISPLAY") == nullptr || (driver != nullptr && driver[0] != 0 && std::strcmp(driver, "x11") != 0))
			return;
		// Before the first Xlib call of any thread; libX11 before 1.8 needs it.
		if (XInitThreads() == 0)
			return;
		otherErrors = XSetErrorHandler(OnXError);
		std::atexit(OnExit);
		screen.x = configHandler->GetInt("WindowPosX");
		screen.y = configHandler->GetInt("WindowPosY");
		if (!configHandler->GetBool("Fullscreen")) {
			screen.width = configHandler->GetInt("XResolutionWindowed");
			screen.height = configHandler->GetInt("YResolutionWindowed");
		}
		screen.usable = true;
		Show();
	}

	void WaitForPicture()
	{
		if (!screen.active)
			return;
		std::unique_lock<std::mutex> lock(screen.mutex);
		screen.changed.wait_for(lock, FIRST_PICTURE_LIMIT, [] { return screen.settled; });
	}

	void Attach(SDL_Window* window)
	{
		if (!screen.usable)
			return;
		SDL_SysWMinfo info;
		SDL_VERSION(&info.version);
		if (SDL_GetWindowWMInfo(window, &info) == SDL_TRUE && info.subsystem == SDL_SYSWM_X11) {
			screen.engineWindow = window;
			screen.parent = info.info.x11.window;
		} else {
			Kill();
		}
	}

	bool Available() { return screen.usable; }

	void Next()
	{
		if (!screen.active)
			ChoosePicture();
	}

	void Show()
	{
		if (!screen.usable || screen.active)
			return;
		// From what the window shows: at the end of the last showing, the frame it fades to.
		if (screen.ending) {
			std::vector<std::uint32_t> last;
			Close(&last);
			if (!screen.usable)
				return;
			screen.cover = std::move(last);
		} else if (screen.engineWindow != nullptr) {
			Capture(GL_FRONT);
		}
		scene.taken = false;
		screen.active = true;
		screen.stop = screen.drawn = screen.fade = screen.faded = screen.cut = false;
		screen.running = true;
		screen.thread = std::thread(Run);
	}

	bool Active() { return screen.active && !screen.failed; }

	void Finish()
	{
		if (!screen.active)
			return;
		screen.active = false;
		screen.ending = true;
		if (!screen.drawn) {
			Close();
			return;
		}
		// A game that draws the scene itself goes on where this leaves off: no fade, which would
		// show one of its frames held still. Otherwise to its first frame. Only the thread's start
		// reads the cover otherwise, and it has drawn since.
		screen.cut = scene.taken;
		if (!scene.taken)
			Capture(GL_BACK);
		screen.fade.store(true, std::memory_order_release);
	}

	void Retire()
	{
		if (screen.failed || (screen.ending && screen.faded))
			Close();
	}

	void Kill()
	{
		Close();
		drawn = {}; // its context goes
		if (screen.context != nullptr)
			screen.gl.glXDestroyContext(screen.display, screen.context);
		if (screen.display != nullptr)
			XCloseDisplay(screen.display);
		screen.context = nullptr;
		screen.display = nullptr;
		screen.program = 0;
		screen.usable = false;
		screen.parent = 0;
		screen.engineWindow = nullptr;
	}
}

#endif
