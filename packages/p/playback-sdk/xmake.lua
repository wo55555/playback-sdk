package("playback-sdk")
    set_kind("library", {headeronly = true})
    set_homepage("https://github.com/wo55555/playback-sdk")
    set_description("Header-only C++20 SDK and stable V1 C ABI for Playback mod data channels (Minecraft Bedrock replay mod).")

    add_urls("https://github.com/wo55555/playback-sdk.git")
    add_versions("1.0.0-alpha.1", "v1.0.0-alpha.1")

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

        assert(package:check_cxxsnippets({test = [[
            #include <playback/sdk/sdk.hpp>

            struct SdkSampleState {
                int32_t value = 0;
                bool operator==(SdkSampleState const&) const = default;
            };

            template <>
            struct playback::sdk::Codec<SdkSampleState> {
                static void write(playback::sdk::Writer& w, SdkSampleState const& v) { w.i32(v.value); }
                static bool read(playback::sdk::Reader& r, SdkSampleState& out) {
                    out.value = r.i32();
                    return r.ok();
                }
            };

            void testSdk() {
                using SchemaCheck = playback::sdk::Schema<SdkSampleState>;
                using LocalVarCheck = playback::sdk::LocalVar<SdkSampleState>;
                using ClockCheck = playback::sdk::TimelineClock;
                (void)sizeof(ClockCheck);
                (void)playback::sdk::runMode();
            }
        ]]}, {configs = {languages = "c++20"}}))
    end)
