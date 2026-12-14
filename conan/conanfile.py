from conan import ConanFile
from conan.tools.cmake import CMakeToolchain, CMakeDeps


class SmlqSfwConan(ConanFile):
    name = "smlq_sfw"
    settings = "os", "compiler", "build_type", "arch"

    def requirements(self):
        self.requires("aw_tpl/[*]")
        self.requires("aw_tobus/[*]")
        self.requires("tdlib/1.8.71")
        self.requires("fmt/12.1.0")
        self.requires("spdlog/1.17.0")
        self.requires("catch2/3.16.1")
        self.requires("nlohmann_json/3.12.0")
        self.requires("prometheus-cpp/1.3.0")
        # The HTTP server infra/telemetry serves /metrics, /health and /ready from: prometheus-cpp's pull component
        # already brings the same recipe transitively, so the closure — and the lock — is unchanged; naming it is
        # what lets a telemetry TU include its headers and link its library directly.
        self.requires("civetweb/1.16")
        self.requires("ctre/3.11.0")
        # The HTTP client behind core::llm::ILLMClient (Alpha 2). Its recipe ranges openssl and zlib; pinning them
        # here to what recipes/tdlib already pins keeps one OpenSSL and one zlib in the binary — an unlocked
        # resolve would otherwise pick the newest a range allows and link a second copy beside TDLib's.
        self.requires("libcurl/8.23.0")
        self.requires("openssl/3.3.2")
        self.requires("zlib/1.3.1")
        # The conversation store behind core::IMemoryStore (Memory). A separate copy from TDLib's: its bundled
        # SQLite is built with the tdsqlite3_ prefix, so the two never collide at link time.
        self.requires("sqlite3/3.49.1")
        # The OGG/Opus encoder behind core::media::ITTSClient (Voice): libopus and libogg, the ConanCenter names of
        # the two, built from source and linked statically — the release binary needs no external encoder. Pure C
        # with nothing to narrow: the recipes' defaults are what the voice note is encoded with.
        self.requires("opus/1.6.1")
        self.requires("ogg/1.3.5")

    def configure(self):
        # Pull-only exposer: no push gateway, no zlib compression.
        self.options["prometheus-cpp"].with_push = False
        self.options["prometheus-cpp"].with_compression = False
        # SQLite: the library only. The CLI, extension loading and the unused math/rtree modules stay out — the
        # store opens one fixed file and never loads an extension.
        self.options["sqlite3"].build_executable = False
        self.options["sqlite3"].omit_load_extension = True
        self.options["sqlite3"].enable_math_functions = False
        self.options["sqlite3"].enable_rtree = False
        # libcurl: HTTP(S) only, the one protocol core::llm::ILLMClient's adapter opens. Every other protocol is
        # compiled out, so a wrong-scheme endpoint cannot be reached even by a misconfiguration, and the binary
        # carries none of their parsers. The recipe's defaults already give openssl TLS and no HTTP/2. These
        # options reach the autotools build only; the recipe's CMake path (MSVC) maps none of them. The lock's
        # libtool/autoconf/pkgconf/meson/ninja entries are that autotools toolchain — the recipe offers no CMake
        # switch on Linux, and Conan ignores a `libcurl/*:use_cmake` option (docs/DEPENDENCIES.md, What is pinned, and what floats).
        for option in ("with_ftp", "with_file", "with_dict", "with_telnet", "with_tftp", "with_pop3", "with_imap",
                       "with_smtp", "with_gopher", "with_mqtt", "with_rtsp", "with_docs", "with_misc_docs"):
            self.options["libcurl"][option] = False

    def generate(self):
        tc = CMakeToolchain(self)
        # No root CMakeUserPresets.json: CMakePresets.json's base preset loads conan_toolchain.cmake from
        # build/<preset>/ directly, so nothing reads Conan's include of its own "conan-debug" preset. Left in place,
        # that file names whichever build/<preset>/ was installed last, and CMake refuses every `cmake --preset`
        # while the file it includes is missing (scripts/deps.py removes one left over from before this).
        tc.user_presets_path = None
        tc.generate()
        CMakeDeps(self).generate()
