package("playback-sdk")
    set_kind("library", {headeronly = true})
    set_homepage("https://github.com/wo55555/playback-sdk")
    set_description("Header-only C++20 SDK and stable V1 C ABI for Playback mod data channels (Minecraft Bedrock replay mod).")

    add_urls("https://github.com/wo55555/playback-sdk.git")

    on_install(function (package)
        os.cp("include", package:installdir())
    end)

    on_test(function (package)
        assert(package:check_cxxsnippets({test = [[
            #include <playback/sdk/playback.hpp>

            struct SampleState {
                int32_t value = 0;
                bool operator==(SampleState const&) const = default;
            };

            struct SampleEvent {
                uint32_t soundId = 0;
            };

            template <>
            struct playback::sdk::Codec<SampleState> {
                static void write(playback::sdk::Writer& w, SampleState const& v) { w.i32(v.value); }
                static bool read(playback::sdk::Reader& r, SampleState& out) {
                    out.value = r.i32();
                    return r.ok();
                }
            };

            template <>
            struct playback::sdk::Codec<SampleEvent> {
                static void write(playback::sdk::Writer& w, SampleEvent const& v) { w.u32(v.soundId); }
                static bool read(playback::sdk::Reader& r, SampleEvent& out) {
                    out.soundId = r.u32();
                    return r.ok();
                }
            };

            void test() {
                playback::sdk::StateChannel<SampleState> stateCh("test:state", 1);
                playback::sdk::EventChannel<SampleEvent> eventCh("test:event", 1);
                stateCh.ensureRegistered();
                eventCh.ensureRegistered();
                (void)stateCh.latest(0, 0);
                (void)playback::sdk::available();
            }
        ]]}, {configs = {languages = "c++20"}}))
    end)
