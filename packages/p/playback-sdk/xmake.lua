package("playback-sdk")
    set_kind("library", {headeronly = true})
    set_homepage("https://github.com/wo55555/playback-sdk")
    set_description("Header-only C++ SDK for Playback mod data channels (Minecraft Bedrock replay mod).")

    add_urls("https://github.com/wo55555/playback-sdk.git")

    on_install(function (package)
        os.cp("include", package:installdir())
    end)

    on_test(function (package)
        assert(package:check_cxxsnippets({test = [[
            #include <playback/sdk/playback.hpp>

            struct Sample {
                int32_t value = 0;
            };

            template <>
            struct playback::sdk::Codec<Sample> {
                static void write(playback::sdk::Writer& w, Sample const& v) { w.putI32(v.value); }
                static bool read(playback::sdk::Reader& r, Sample& out) {
                    out.value = r.getI32();
                    return r.ok();
                }
            };

            void test() {
                playback::sdk::Channel<Sample> channel("test:sample", 1);
                channel.ensureRegistered();
                (void)channel.latest(0, 0);
            }
        ]]}, {configs = {languages = "c++20"}}))
    end)
