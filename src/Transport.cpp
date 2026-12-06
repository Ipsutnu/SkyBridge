// SkyBridge 1.0.0
//
// Para integrar outro mod, inclua API.h. Este arquivo entra no build da DLL
// SkyBridge, junto com MenuTranslations.h e o PCH configurado pelo CMake.
//
// Fluxo do consumidor, sempre na thread do jogo:
// 1. Obtenha SkyBridge::Get() e registre o canal com registerChannel().
// 2. Opcionalmente, instale regras de recebimento e descoberta com addReceiveRule().
// 3. Enfileire mensagens com send() e leia a caixa de entrada com receive().
// 4. Informe posições e atividade quando sua sessão precisar desses recursos.
//
// Esta cópia usa a mesma implementação da versão 1.0.0. As alterações são
// comentários e formatação. O SDK e o protocolo transmitido são os mesmos.

#include "API.h"
#include "MenuTranslations.h"
#include <deque>
#include <filesystem>
#include <spdlog/sinks/basic_file_sink.h>
#include <atomic>
#include <bit>
#include <unordered_set>
#include <thread>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <optional>
#include <unordered_map>

// Preferências do INI, traduções do menu e diagnóstico opcional.
// As ações do menu que alteram o transporte são encaminhadas à thread do jogo.
namespace diagnostics
{
    
    using Clock = std::chrono::steady_clock;
    
    using namespace std::chrono_literals;
    
    std::shared_ptr<spdlog::logger> log;
    std::atomic_bool enabled{};
    std::filesystem::path ini;
    std::atomic_uint language{};
    
    
    const translations::Text& Text()
    {
        return translations::languages[language.load()];
    }


    void SetLanguage(unsigned index)
    {
        const std::wstring code(translations::languages[index].code,
            translations::languages[index].code + std::strlen(translations::languages[index].code));
    
        if (WritePrivateProfileStringW(L"Translations", L"Language", code.c_str(), ini.c_str())) language = index;
    
        else if (log) log->warn("Could not save Translations/Language to SkyBridge.ini");
    }
    
    
    std::array<std::array<unsigned, 16>, SkyBridge::LastPublicChannel + 1> counts{};
    Clock::time_point interval{}, nextPose{};


    void Init()
    {
    
        ini = std::filesystem::absolute(L"Data/SKSE/Plugins/SkyBridge.ini");
    
        char code[16]{};
    
        GetPrivateProfileStringA("Translations", "Language", "EN", code, sizeof(code), ini.string().c_str());
    
    
        for (unsigned index = 0; index < translations::languages.size(); ++index) {
            if (_stricmp(code, translations::languages[index].code) == 0) {
                language = index;
                break;
            }
        }
    
    
        enabled = GetPrivateProfileIntW(L"Debug", L"Logs", 0, ini.c_str()) != 0;
    
    
        try {
            if (const auto directory = SKSE::log::log_directory()) {
                log = spdlog::basic_logger_mt("SkyBridge diagnostics", (*directory / "SkyBridge.log").string(), true);
                log->flush_on(spdlog::level::info);
                if (enabled) log->info("SkyBridge diagnostics enabled from INI");
            }
        } catch (const spdlog::spdlog_ex& e) {
            SKSE::log::warn("SkyBridge diagnostics unavailable: {}", e.what());
        }
    }

    
    
    bool Enabled()
    {
        return enabled && log;
    }



    void Summarize(Clock::time_point now)
    {
        if (interval == Clock::time_point{}) interval = now;
    
        if (now - interval < 5s) return;
    
    
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - interval).count();
    
        unsigned total = 0;
        std::string breakdown;
    
    
        for (unsigned channel = 1; channel < counts.size(); ++channel) {
    
            for (unsigned kind = 1; kind < counts[channel].size(); ++kind) {
    
                const auto count = counts[channel][kind];
    
                if (!count) continue;
    
                total += count;
    
                fmt::format_to(std::back_inserter(breakdown), " ch{}/type{}={}", channel, kind, count);
            }
        }
    
    
        log->info("TX interval_ms={} total={}{}", ms, total, breakdown);
        counts = {};
        interval = now;
    }



    void Toggle()
    {
        const bool value = !enabled.load();
    
    
        if (!WritePrivateProfileStringW(L"Debug", L"Logs", value ? L"1" : L"0", ini.c_str())) {
            if (log) log->warn("Could not save Debug/Logs to SkyBridge.ini");
            return;
        }
    
    
        if (log) log->info("SkyBridge diagnostics {}", value ? "enabled" : "disabled");
    
        counts = {};
        interval = {};
        nextPose = {};
        enabled = value;
    }


    
    bool (*checkbox)(const char*, bool*){};
    
    void RegisterOnlineMenu(HMODULE module, void (*add)(const char*, void (__stdcall*)()));
    
    
    void __stdcall Draw()
    {
        bool value = enabled;
    
        if (checkbox((std::string(Text().debugLogs) + "###BridgeDebug").c_str(), &value)) SKSE::GetTaskInterface()->AddTask(Toggle);
    }

    void RegisterMenu()
    {
        const auto module = GetModuleHandleW(L"SKSEMenuFramework.dll");
    
    
        if (!module) return;
    
        const auto add = reinterpret_cast<void (*)(const char*, void (__stdcall*)())>(GetProcAddress(module, "AddSectionItem"));
    
        checkbox = reinterpret_cast<decltype(checkbox)>(GetProcAddress(module, "igCheckbox"));
    
    
        if (add && checkbox) {
            RegisterOnlineMenu(module, add);
            add("SkyBridge/Debug", Draw);
        }
    }

    
    
    std::string Matrix(const RE::NiMatrix3& matrix)
    {
    
        const auto& m = matrix.entry;
    
        return fmt::format("[{:.4f},{:.4f},{:.4f};{:.4f},{:.4f},{:.4f};{:.4f},{:.4f},{:.4f}]",
            m[0][0], m[0][1], m[0][2], m[1][0], m[1][1], m[1][2], m[2][0], m[2][1], m[2][2]);
    }
}

// Camada de transmissão por poses do PlayerHub. Ela não conhece as regras dos mods consumidores.
namespace transport
{
    namespace
    {
        using Word = std::uint64_t;
        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;
        using Time = Clock::time_point;
        
        
        struct Packet : SkyBridge::ReceivedPacket {
        
            unsigned channel{};
        
            explicit operator bool() const
            {
                return session != 0;
            }
        
            bool operator==(const Packet& other) const {
                return kind == other.kind && session == other.session && serial == other.serial &&
                    data == other.data && channel == other.channel;
            }
        };
        
        
        constexpr unsigned Header = 8;
        constexpr unsigned Joints = 29;
        constexpr auto Hold = 250ms;
        constexpr auto Gap = 75ms;
        constexpr auto Stable = 70ms;
        constexpr std::uint8_t Unused = 255;
        
        using Symbols = std::array<std::uint8_t, 30>;

        
        Word Mask(unsigned bits)
        {
            return (Word{1} << bits) - 1;
        }
        
        
        unsigned CRC(unsigned header, Word payload)
        {
        
            unsigned crc = 0;
        
            for (unsigned i = 0; i < 10; ++i) {
                crc ^= i < 2 ? (header >> (i * 8)) & 255u : (payload >> ((i - 2) * 8)) & 255u;
                for (unsigned b = 0; b < 8; ++b) crc = ((crc << 1) ^ ((crc & 128u) ? 7u : 0u)) & 255u;
            }
        
            return crc;
        }

        
        
        unsigned Symbol(unsigned value, unsigned levels)
        {
            return value * 30 / (levels - 1);
        }

        
        
        const RE::NiMatrix3& Pose(unsigned joint, unsigned symbol)
        {
        
            // The palm-side bend uses the stock finger rig's local X axis.
            constexpr std::array steps{0.044f, 0.050f, 0.035f}; // proximal, middle, distal
        
            static const auto rotations = [steps] {
        
                std::array<std::array<RE::NiMatrix3, 31>, steps.size()> poses{};
                for (unsigned segment = 0; segment < steps.size(); ++segment) {
        
                    for (unsigned i = 0; i < poses[segment].size(); ++i) {
        
                        const float angle = (static_cast<float>(i) + 1.0f) * steps[segment];
                        const auto c = std::cos(angle), s = std::sin(angle);
        
                        poses[segment][i] = RE::NiMatrix3{{1,0,0}, {0,c,-s}, {0,s,c}};
                    }
                }
        
                return poses;
            }();
        
            const unsigned segment = joint % 15 < 3 ? 2 : joint % 3; // keep the thumb range smaller
        
            return rotations[segment][symbol];
        }

        bool Near(const RE::NiMatrix3& a, const RE::NiMatrix3& b, float tolerance)
        {
        
            for (unsigned i = 0; i < 3; ++i) {
                for (unsigned j = 0; j < 3; ++j) {
                    if (!(std::abs(a.entry[i][j] - b.entry[i][j]) <= tolerance)) return false;
                }
            }
        
            return true;
        }

        // Mantém os dois formatos no ar: canais até 15 usam o cabeçalho antigo;
        // canais acima de 15 usam o cabeçalho estendido. Ambos carregam 35 bits de dados.
        
        
        Symbols Encode(Packet packet)
        {
        
            const bool extended = packet.channel > 15;
        
            const unsigned header = extended ? 0x9u | (packet.channel << 4) | ((packet.serial & 15u) << 12) :
                0x8u | (packet.channel << 4) | (packet.serial << 8);
        
            const Word payload = static_cast<unsigned>(packet.kind) | (Word{packet.session} << 4) | (packet.data << 20);
            const Word body = payload | (Word{CRC(header, payload)} << 55);
        
            Symbols symbols;
        
            symbols.fill(Unused);
        
        
            for (unsigned i = 0; i < Header; ++i) symbols[i] = Symbol((header >> (2 * i)) & 3u, 4);
            for (unsigned i = Header; i < Joints; ++i) symbols[i] = Symbol((body >> ((i - Header) * 3)) & 7u, 8);
        
        
            return symbols;
        }

        // Decodifica a pose observada e descarta cabeçalhos, símbolos ou CRC inválidos.
        // O CRC detecta erros de transmissão; não autentica a origem do pacote.
        Packet Decode(const std::array<RE::NiMatrix3*, 30>& matrices)
        {
            const auto read = [](const RE::NiMatrix3* matrix, unsigned joint, unsigned levels) -> std::optional<unsigned> {
        
                if (!matrix) return {};
        
                for (unsigned i = 0; i < levels; ++i) {
                    if (Near(*matrix, Pose(joint, Symbol(i, levels)), 0.039f)) return i;
                }
        
                return {};
            };
        
        
            unsigned header = 0;
        
            for (unsigned i = 0; i < Header; ++i) {
        
                const auto value = read(matrices[i], i, 4);
        
                if (!value) return {};
        
                header |= *value << (2 * i);
        
                if (i == 1 && header != 8 && header != 9) return {};
            }
        
        
            const bool extended = (header & 15u) == 9;
        
            const unsigned channel = (header >> 4) & (extended ? 255u : 15u);
        
            if (!channel || (extended && channel <= 15)) return {};
        
            Word body = 0;
        
            for (unsigned i = Header; i < Joints; ++i) {
                const auto value = read(matrices[i], i, 8);
                if (!value) return {};
                body |= Word{*value} << ((i - Header) * 3);
            }
        
        
            const auto payload = body & Mask(55);
        
            const auto kind = static_cast<unsigned>(payload & 15);
        
            if (CRC(header, payload) != (body >> 55) || !kind) return {};
        
            return {{kind, static_cast<unsigned>((payload >> 4) & 65535), header >> (extended ? 12 : 8), 0, payload >> 20}, channel};
        }
        
        
        
        constexpr std::array<std::string_view, 30> Fingers{
            "NPC L Finger00 [LF00]", "NPC L Finger01 [LF01]", "NPC L Finger02 [LF02]",
            "NPC L Finger10 [LF10]", "NPC L Finger11 [LF11]", "NPC L Finger12 [LF12]",
            "NPC L Finger20 [LF20]", "NPC L Finger21 [LF21]", "NPC L Finger22 [LF22]",
            "NPC L Finger30 [LF30]", "NPC L Finger31 [LF31]", "NPC L Finger32 [LF32]",
            "NPC L Finger40 [LF40]", "NPC L Finger41 [LF41]", "NPC L Finger42 [LF42]",
            "NPC R Finger00 [RF00]", "NPC R Finger01 [RF01]", "NPC R Finger02 [RF02]",
            "NPC R Finger10 [RF10]", "NPC R Finger11 [RF11]", "NPC R Finger12 [RF12]",
            "NPC R Finger20 [RF20]", "NPC R Finger21 [RF21]", "NPC R Finger22 [RF22]",
            "NPC R Finger30 [RF30]", "NPC R Finger31 [RF31]", "NPC R Finger32 [RF32]",
            "NPC R Finger40 [RF40]", "NPC R Finger41 [RF41]", "NPC R Finger42 [RF42]"
        };
        
        
        
        // Cache dos nós do esqueleto. A pose original só volta se a rotação ainda for a
        // última escrita pelo Bridge, para evitar sobrescrever uma animação externa.
        struct Bones
        {
        
            RE::BSTSmartPointer<RE::BShkbAnimationGraph> graph;
        
            const RE::hkaSkeleton* skeleton{};
        
            std::array<int, Fingers.size()> indices{};
            std::array<RE::NiMatrix3, Fingers.size()> saved{};
            std::optional<Symbols> written;
        
            unsigned boneCount{};

        
        
            RE::NiMatrix3* Rotation(unsigned index) const
            {
        
                const auto& entry = graph->boneNodes[static_cast<unsigned>(indices[index])];
        
                if (!entry.node) return nullptr;
        
                const auto slot = static_cast<std::int32_t>(entry.unk08);
        
                if (slot < 0) return &entry.node->local.rotate;
        
                auto* tree = static_cast<RE::BSFlattenedBoneTree*>(entry.node);
        
                auto& data = tree->GetRuntimeData();
        
                if (!data.boneEntries || static_cast<unsigned>(slot) >= data.numBones) return nullptr;
        
                auto& bone = data.boneEntries[slot];
        
                return bone.node ? &bone.node->local.rotate : &bone.local.rotate;
            }

        
        
            template <class Function>
            bool Access(RE::Actor& actor, Function use)
            {
        
                auto* root = actor.Get3D(false);
        
                RE::BSTSmartPointer<RE::BSAnimationGraphManager> manager;
        
                if (!root || !actor.GetAnimationGraphManager(manager) || !manager) return false;
        
                RE::BSSpinLockGuard lock{manager->GetRuntimeData().updateLock};
        
        
                for (const auto& candidate : manager->graphs) {
        
                    if (!candidate || candidate->rootNode != root) continue;
        
        
                    const auto* setup = candidate->characterInstance.setup.get();
                    const auto* current = setup ? setup->animationSkeleton.get() : nullptr;
        
        
                    if (!current) return false;
        
                    if (graph != candidate || skeleton != current || boneCount != candidate->boneNodes.size()) {
                        graph = candidate;
                        skeleton = current;
                        boneCount = candidate->boneNodes.size();
                        written.reset();
                        indices.fill(-1);
        
        
                        const auto size = std::min(static_cast<unsigned>(current->bones.size()), graph->boneNodes.size());
        
                        for (unsigned i = 0; i < size; ++i) {
        
                            const auto& nameField = current->bones[i].name;
        
                            std::uintptr_t taggedName{};
        
                            static_assert(sizeof(taggedName) == sizeof(nameField));
        
                            std::memcpy(&taggedName, &nameField, sizeof(taggedName));
        
                            const auto name = reinterpret_cast<const char*>(taggedName & ~std::uintptr_t{1});
        
                            if (!name) continue;
        
                            const auto found = std::ranges::find(Fingers, std::string_view{name});
        
                            if (found != Fingers.end()) indices[found - Fingers.begin()] = static_cast<int>(i);
                        }
        
        
                        const auto missing = std::ranges::count(indices, -1);
        
                        SKSE::log::debug("Bridge mapping actor={:08X} fingers={}/{}", actor.GetFormID(),
                            Fingers.size() - missing, Fingers.size());
                    }
        
        
                    std::array<RE::NiMatrix3*, Fingers.size()> rotations{};
        
        
                    for (unsigned i = 0; i < rotations.size(); ++i) {
                        if (indices[i] >= 0) rotations[i] = Rotation(i);
                    }
        
                    use(rotations);
        
                    return true;
                }
        
                return false;
            }

            bool Write(RE::Actor& actor, std::optional<Symbols> symbols)
            {
        
        
                bool complete = true;
        
        
                const auto now = Clock::now();
                const bool sample = symbols && diagnostics::Enabled() && now >= diagnostics::nextPose;
        
                std::array<RE::NiMatrix3, 30> originals{};
                std::bitset<30> sampled;
        
        
                const bool mapped = Access(actor, [&](const auto& rotations) {
        
                    for (unsigned i = 0; i < rotations.size(); ++i) {
        
                        const auto before = written ? (*written)[i] : Unused;
                        const auto after = symbols ? (*symbols)[i] : Unused;
        
        
                        if (before == Unused && after == Unused) continue;
        
                        if (!rotations[i]) {
                            if (after != Unused) complete = false;
                            continue;
                        }
        
        
                        auto& rotation = *rotations[i];
                        const bool owned = before != Unused && Near(rotation, Pose(i, before), 0.00001f);
        
        
                        if (after != Unused) {
        
                            if (!owned) saved[i] = rotation;
        
                            if (sample) {
                                originals[i] = saved[i];
                                sampled.set(i);
                            }
        
        
                            rotation = Pose(i, after);
                        } else if (owned) {
                            rotation = saved[i];
                        }
                    }
                    written = symbols;
                });
        
        
                if (sampled.any()) {
        
                    diagnostics::nextPose = now + 5s;
        
                    for (unsigned i = 0; i < sampled.size(); ++i) {
        
                        if (!sampled[i]) continue;
        
                        diagnostics::log->info("POSE bone={} symbol={} local_before={} local_written={}",
                            Fingers[i], (*symbols)[i], diagnostics::Matrix(originals[i]),
                            diagnostics::Matrix(Pose(i, (*symbols)[i])));
                    }
                }
                return mapped && complete;
            }

        
            Packet Read(RE::Actor& actor)
            {
                Packet result{};
                Access(actor, [&](const auto& rotations) { result = Decode(rotations); });
                return result;
            }
        };

        //--------------------------------------------------------------------------------------------

        class PoseAPI
        {
        
        public:
            virtual std::uint32_t OpenPoseWindow(const char*) noexcept = 0;
            virtual void ClosePoseWindow(std::uint32_t) noexcept = 0;
        };

        PoseAPI* API()
        {
            const auto module = GetModuleHandleW(L"PlayerHub.dll");
        
            if (!module || REL::Module::IsVR()) return nullptr;
        
            const auto request = reinterpret_cast<void* (*)(std::uint32_t)>(GetProcAddress(module, "RequestPluginAPI"));
        
            return request ? static_cast<PoseAPI*>(request(1)) : nullptr;
        }

        
        struct Stream
        {
            RE::ActorHandle actor;
            Bones bones;
            Packet candidate, consumed;
            Time since{};
        };

        
        std::unordered_map<RE::FormID, Stream> streams;
        
        Bones local;
        
        std::uint32_t hold{};
        
        unsigned serial{}, writes{};
        
        Packet outgoing;
        
        Symbols symbols;
        
        Time end{}, ready{}, scanAt{};
        
        bool apiReported{};
        
        PoseAPI* poseAPI{};


        void Restore(RE::PlayerCharacter& player)
        {
            if (local.written) local.Write(player, {});
        }


        void CloseWindow()
        {
            if (hold && poseAPI) poseAPI->ClosePoseWindow(hold);
            hold = 0;
        }


        bool Nearby(RE::Actor& actor, RE::PlayerCharacter& player)
        {
        
            return &actor != &player && actor.IsDynamicForm() && actor.Get3D(false) &&
        
                actor.GetWorldspace() == player.GetWorldspace() &&
                
                (player.GetWorldspace() || actor.GetParentCell() == player.GetParentCell()) &&
                
                actor.GetPosition().GetDistance(player.GetPosition()) <= 4096.0f;
        }
    }

    bool Available()
    {
        if (!poseAPI) poseAPI = API();
        
        if (!apiReported) {
            apiReported = true;
            SKSE::log::warn("SkyBridge PlayerHub pose API available={}", poseAPI != nullptr);
        }
        
        return poseAPI != nullptr;
    }

    
    // Inicia uma janela de pose para um pacote já escolhido pelo agendador.
    // O serial é atribuído aqui e pode dar a volta; não serve como confirmação de entrega.
    bool Transmit(Packet packet)
    {
        if (!packet || outgoing || Clock::now() < ready || !Available()) return false;
        
        if (!hold) {
            hold = poseAPI->OpenPoseWindow("SkyBridge online");
            if (!hold) {
                SKSE::log::warn("SkyBridge failed to open pose window");
                ready = Clock::now() + 1s;
                return false;
            }
        }
        
        packet.serial = serial++ & 255;
        
        outgoing = packet;
        
        symbols = Encode(packet);
        
        writes = 0;
        
        end = Clock::now() + Hold;
        
        
        SKSE::log::debug("SkyBridge TX table={} kind={} serial={} data={:X}", packet.session, static_cast<unsigned>(packet.kind), packet.serial, packet.data);
        return true;
    }

    bool Ready()
    {
        return !outgoing && Clock::now() >= ready;
    }



    void Reset();



    // Atualiza a pose local, restaura o esqueleto ao fim do envio e observa até 64 atores
    // próximos. A mesma pose precisa permanecer estável antes de gerar um recebimento.
    void Tick(const std::function<void(std::uint32_t, Packet)>& receive)
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
    
    
        if (!player || !player->Get3D(false) || !player->GetParentCell() || player->IsDead()) {
            if (outgoing || hold || !streams.empty()) Reset();
            return;
        }
    
    
        if (!Available()) return;
    
        const auto now = Clock::now();
    
    
        if (outgoing && now >= end) {
            if (diagnostics::Enabled()) {
    
                if (writes) ++diagnostics::counts[outgoing.channel][outgoing.kind];
    
                diagnostics::log->info("TX channel={} type={} session={} serial={} pose_writes={}",
                    outgoing.channel, outgoing.kind, outgoing.session, outgoing.serial, writes);
            }
    
    
            Restore(*player);
    
    
            SKSE::log::debug("SkyBridge TX done serial={} samples={}", outgoing.serial, writes);
            outgoing = {};
            ready = now + Gap;
        }
    
    
        if (outgoing && local.Write(*player, symbols)) ++writes;
    
        if (!outgoing && now > ready + 1s) CloseWindow();
    
    
        if (now >= scanAt) {
    
    
            scanAt = now + 350ms;
    
    
            struct Candidate { RE::ActorHandle handle; RE::FormID id; float distance; };
    
            std::vector<Candidate> candidates;
            std::unordered_set<RE::FormID> seen;
    
    
            const auto add = [&](RE::Actor& actor) {
                if (Nearby(actor, *player) && seen.insert(actor.GetFormID()).second)
                    candidates.push_back({actor.GetHandle(), actor.GetFormID(),
                        actor.GetPosition().GetDistance(player->GetPosition())});
            };
    
    
            if (auto* list = RE::ProcessLists::GetSingleton()) {
                for (const auto& handle : list->highActorHandles) if (auto actor = handle.get()) add(*actor);
            }
    
    
    
            player->GetParentCell()->ForEachReference([&](RE::TESObjectREFR* ref) {
                if (auto* actor = ref ? ref->As<RE::Actor>() : nullptr) add(*actor);
                return RE::BSContainer::ForEachResult::kContinue;
            });
    
    
    
            const auto limit = std::min<std::size_t>(64, candidates.size());
    
    
            std::partial_sort(candidates.begin(), candidates.begin() + limit, candidates.end(),
                [](const Candidate& a, const Candidate& b) {
                    return std::pair{a.distance, a.id} < std::pair{b.distance, b.id};
                });
    
    
            seen.clear();
    
    
            for (std::size_t i = 0; i < limit; ++i) {
                const auto& candidate = candidates[i];
                seen.insert(candidate.id);
                streams.try_emplace(candidate.id).first->second.actor = candidate.handle;
            }
    
    
            std::erase_if(streams, [&](const auto& item) { return !seen.contains(item.first); });
        }
        for (auto& [id, stream] : streams) {
    
            auto actor = stream.actor.get();
    
    
            if (!actor) continue;
    
    
            const auto packet = stream.bones.Read(*actor);
    
    
            if (packet != stream.candidate) {
                stream.candidate = packet;
                stream.since = now;
            }
    
    
            if (packet && packet != stream.consumed && now - stream.since >= Stable) {
                stream.consumed = packet;
                SKSE::log::debug("SkyBridge RX actor={:08X} table={} kind={} serial={} data={:X}", id, packet.session, static_cast<unsigned>(packet.kind), packet.serial, packet.data);
                receive(id, packet);
            }
        }
    }

    
    
    void Reset()
    {
        if (auto* player = RE::PlayerCharacter::GetSingleton()) Restore(*player);
        CloseWindow();
        outgoing = {};
        ready = {};
        scanAt = {};
        streams.clear();
        local = {};
    }
}




// Serviço usado pela API pública: registro de canais, agendamento e sessão do jogo.
namespace
{
    using namespace std::chrono_literals;
    using Time = diagnostics::Clock::time_point;
    using Priority = SkyBridge::Priority;
    
    constexpr std::array distanceBands{350.0f, 800.0f, 1200.0f, 2048.0f, 3072.0f, 4096.0f};

    struct QueuedPacket
    {
        SkyBridge::ReceivedPacket packet;
        Time queued;
        Priority priority;
    };


    struct Channel {
        std::deque<QueuedPacket> pending, inbox;
    };


    struct SessionPosition
    {
        std::array<std::optional<float>, 3> coordinates;
        Time seen;
    };
    
    
    std::unordered_map<std::uint64_t, SessionPosition> positions;

    
    
    std::uint64_t PositionKey(unsigned channel, unsigned session, RE::FormID actor)
    {
        return (std::uint64_t{actor} << 24) | (std::uint64_t{channel} << 16) | session;
    }

    
    
    SessionPosition* TrackPosition(unsigned channel, unsigned session, RE::FormID actor, Time now)
    {
        const auto key = PositionKey(channel, session, actor);
    
        auto found = positions.find(key);
    
    
        if (found == positions.end()) {
            if (positions.size() >= 1024) return nullptr;
            found = positions.try_emplace(key).first;
        }
    
    
        found->second.seen = now;
        return &found->second;
    }

    
    
    // Resolve a distância a partir das posições que o consumidor informa. Sem posição
    // registrada, tenta localizar o ator no jogo. A distância altera a prioridade, não o destino.
    unsigned DistanceBand(unsigned channel, const SkyBridge::ReceivedPacket& packet, const RE::PlayerCharacter& player)
    {
    
        const auto distanceTo = [&](const SessionPosition& position) -> std::optional<float> {
            const auto& [x, y, z] = position.coordinates;
            if (!x || !y || !z) return {};
            return player.GetPosition().GetDistance({*x, *y, *z});
        };
    
    
        const auto band = [](float distance) {
            return static_cast<unsigned>(std::lower_bound(distanceBands.begin(), distanceBands.end(), distance) -
                distanceBands.begin());
        };
    
    
        const auto knownDistance = [&](RE::FormID actor) -> std::optional<float> {
            const auto it = positions.find(PositionKey(channel, packet.session, actor));
            return it == positions.end() ? std::nullopt : distanceTo(it->second);
        };
    
    
        if (packet.actor) {
            if (const auto distance = knownDistance(packet.actor)) return band(*distance);
        }
    
    
        if (const auto distance = knownDistance(0)) return band(*distance);
    
    
        // Some legacy requests name a remote session without naming its host.
        // Use learned geometry only when that session identifies a single object.
        std::optional<float> unique;
    
        const auto sessionKey = PositionKey(channel, packet.session, 0);
    
    
        for (const auto& [key, position] : positions) {
            if ((key & 0xffffffu) != sessionKey) continue;
            if (const auto distance = distanceTo(position)) {
                if (unique) { unique.reset(); break; }
                unique = distance;
            }
        }
    
    
        if (unique) return band(*unique);
    
    
        if (const auto* sender = RE::TESForm::LookupByID<RE::Actor>(packet.actor))
            return band(sender->GetPosition().GetDistance(player.GetPosition()));
    
    
        return static_cast<unsigned>(distanceBands.size());
    }

    
    
    auto QueueRank(unsigned channel, const QueuedPacket& entry, const RE::PlayerCharacter& player, Time now)
    {
    
        const auto age = (now - entry.queued) / 500ms;
    
        const auto band = DistanceBand(channel, entry.packet, player);
    
        // Distance breaks ties within a class. Waiting eventually outweighs either.
        return std::pair{age + 8 * static_cast<int>(entry.priority) - static_cast<int>(band), -entry.queued.time_since_epoch().count()};
    }

    
    
    // Compara apenas o primeiro pacote de cada combinação de sessão e ator nesta fila.
    // Entre essas combinações, considera prioridade, distância e tempo de espera.
    auto BestPacket(unsigned channel, std::deque<QueuedPacket>& queue, const RE::PlayerCharacter& player, Time now)
    {
        auto best = queue.begin();
    
        if (queue.size() < 2) return best;
    
        auto rank = QueueRank(channel, *best, player, now);
    
    
        const auto sessionKey = [](const QueuedPacket& entry) {
            return (std::uint64_t{entry.packet.actor} << 16) | entry.packet.session;
        };
    
    
        std::unordered_set<std::uint64_t> sessions{sessionKey(*best)};
    
    
        for (auto it = std::next(queue.begin()); it != queue.end(); ++it) {
    
            if (!sessions.insert(sessionKey(*it)).second) continue;
    
            const auto candidate = QueueRank(channel, *it, player, now);
    
    
            if (candidate > rank) {
                best = it;
                rank = candidate;
            }
        }
        return best;
    }

    
    
    std::array<Channel, SkyBridge::LastPublicChannel + 1> channels;
    
    
    struct ChannelClaim
    {
    
        std::string modId;
    
        std::uint32_t handle{};
    
        std::vector<SkyBridge::ReceiveRule> rules;
    };
    
    
    std::array<ChannelClaim, channels.size()> claims;
    
    std::atomic_bool gameLoaded{}, bridgeEnabled{}, startOnLoad{}, enableOnSend{true}, scheduled{};

    
    std::atomic_bool autoOff{}, passiveListening{true};
    
    std::unordered_map<std::uint64_t, diagnostics::Clock::time_point> announcements;
    
    diagnostics::Clock::time_point nextAnnouncementCleanup{};
    
    std::atomic_int idleMinutes{5};
    
    diagnostics::Clock::time_point lastActivity{};

    
    
    bool Active()
    {
        return gameLoaded && bridgeEnabled;
    }



    SkyBridge::Status BridgeStatus()
    {
    
        if (!gameLoaded) return SkyBridge::Status::NoGame;
    
        if (!bridgeEnabled) return SkyBridge::Status::Disabled;
    
        return transport::Available() ? SkyBridge::Status::Active : SkyBridge::Status::PlayerHubUnavailable;
    }

    
    
    // Descarta os dados temporários e fecha a janela de pose. Os registros de canais
    // e suas regras continuam disponíveis até o processo do Skyrim encerrar.
    void ResetBridge()
    {
        transport::Reset();
        for (auto& channel : channels) channel = {};
        positions.clear();
    }

    
    
    void SaveOnlineValue(const wchar_t* key, const wchar_t* value)
    {
        if (!WritePrivateProfileStringW(L"Online", key, value, diagnostics::ini.c_str())) {
            if (diagnostics::log) diagnostics::log->warn("Could not save Online settings to SkyBridge.ini");
        }
    }

    
    
    void SaveOnlineOption(const wchar_t* key, bool value)
    {
        SaveOnlineValue(key, value ? L"1" : L"0");
    }

    
    
    void SetBridgeEnabled(bool value)
    {
        bridgeEnabled = value;
        if (value) lastActivity = diagnostics::Clock::now();
        else ResetBridge();
    }

    
    
    // Chame quando o jogador fizer uma ação explícita, por exemplo, pressionar Compartilhar.
    // O método respeita a opção de ligar para envios; não é necessário para cada pacote.
    bool RequestEnableForSend()
    {
    
        if (!gameLoaded) return false;
    
        if (!bridgeEnabled && enableOnSend) SetBridgeEnabled(true);
    
        return BridgeStatus() == SkyBridge::Status::Active;
    }

    struct Vec2 { float x, y; };
    struct Vec4 { float x, y, z, w; };
    
    bool (*onlineButton)(const char*, Vec2){};
    void (*sameLine)(float, float){};
    void (*statusText)(Vec4, const char*, ...){};
    void (*wrappedText)(const char*, ...){};
    bool (*sliderInt)(const char*, int*, int, int, const char*, int){};

    
    
    void __stdcall DrawOnline()
    {
        const auto& ui = diagnostics::Text();
        const bool on = bridgeEnabled;
        const auto toggleLabel = std::string(on ? ui.turnOff : ui.turnOn) + "###SkyBridgeToggle";
    
    
        if (onlineButton(toggleLabel.c_str(), {})) {
            SKSE::GetTaskInterface()->AddTask([on] { SetBridgeEnabled(!on); });
        }
    
    
        sameLine(0.0f, -1.0f);
    
        const Vec4 color = on ? Vec4{0.3f, 0.85f, 0.4f, 1.0f} : Vec4{0.95f, 0.35f, 0.35f, 1.0f};
    
        statusText(color, "%s", on ? ui.statusOn : ui.statusOff);
    
        wrappedText("%s", ui.description);
    
    
        bool listen = passiveListening;
    
        const auto listenLabel = std::string(translations::passiveListening[diagnostics::language.load()]) +
            "###BridgePassiveListening";
    
    
        if (diagnostics::checkbox(listenLabel.c_str(), &listen)) {
            SKSE::GetTaskInterface()->AddTask([listen] {
                passiveListening = listen;
                SaveOnlineOption(L"PassiveListening", listen);
            });
        }
    
    
        bool shutdown = autoOff;
    
    
        if (diagnostics::checkbox((std::string(ui.autoOff) + "###BridgeAutoOff").c_str(), &shutdown)) {
    
            SKSE::GetTaskInterface()->AddTask([shutdown] {
                autoOff = shutdown;
                lastActivity = diagnostics::Clock::now();
                SaveOnlineOption(L"AutoOff", shutdown);
            });
        }
    
    
        int minutes = idleMinutes;
    
        if (sliderInt && sliderInt((std::string(ui.timeout) + "###BridgeIdleMinutes").c_str(), &minutes, 1, 60, ui.minutes, 0)) {
            SKSE::GetTaskInterface()->AddTask([minutes] {
                idleMinutes = minutes;
                SaveOnlineValue(L"IdleMinutes", std::to_wstring(minutes).c_str());
            });
        }
    
    
        bool startup = startOnLoad;
    
    
        if (diagnostics::checkbox((std::string(ui.startOnLoad) + "###BridgeStartOnLoad").c_str(), &startup)) {
            SKSE::GetTaskInterface()->AddTask([startup] {
                startOnLoad = startup;
                SaveOnlineOption(L"StartOnLoad", startup);
            });
        }
    
    
        bool wakeOnSend = enableOnSend;
    
    
        if (diagnostics::checkbox((std::string(ui.enableOnSend) + "###BridgeEnableOnSend").c_str(), &wakeOnSend)) {
            SKSE::GetTaskInterface()->AddTask([wakeOnSend] {
                enableOnSend = wakeOnSend;
                SaveOnlineOption(L"EnableOnSend", wakeOnSend);
            });
        }
    }
    
    
    void __stdcall DrawTranslations()
    {
    
        if (wrappedText) wrappedText("%s", diagnostics::Text().selectLanguage);
    
    
        const auto selected = diagnostics::language.load();
    
    
        for (unsigned index = 0; index < translations::languages.size(); ++index) {
            bool checked = selected == index;
            if (diagnostics::checkbox(translations::languages[index].code, &checked) && checked) {
                SKSE::GetTaskInterface()->AddTask([index] { diagnostics::SetLanguage(index); });
            }
        }
    }

    unsigned lastChannel{};

    
    
    // Registra o mesmo número e ID do mod em todos os clientes. O handle retornado
    // pertence ao processo local; ele é usado nas operações seguintes, nunca no pacote.
    std::uint32_t RegisterChannel(std::uint32_t channel, const char* modId)
    {
    
    
        if (channel < SkyBridge::FirstPrivateChannel || channel > SkyBridge::LastPublicChannel || !modId) return 0;
    
        const auto length = strnlen_s(modId, 81);
    
    
        if (!length || length > 80) return 0;
    
        const std::string_view id{modId, length};
    
    
        if (!std::ranges::all_of(id, [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
            })) return 0;
    
    
        const bool privateId = id.starts_with("skybridge.private.");
    
    
        if (privateId != (channel <= SkyBridge::LastPrivateChannel)) return 0;
    
    
        if ((channel == SkyBridge::TVChannel && id != "skybridge.private.skytv") ||
            (channel == SkyBridge::BilliardsChannel && id != "skybridge.private.skybilliards")) return 0;
    
        auto& claim = claims[channel];
    
        if (claim.handle) return claim.modId == id ? claim.handle : 0;
    
    
        claim.modId = id;
        claim.handle = channel + SkyBridge::LastPublicChannel;
    
        return claim.handle;
    }

    unsigned ClaimedChannel(std::uint32_t handle)
    {
    
    
        if (handle <= SkyBridge::LastPublicChannel || handle > 2 * SkyBridge::LastPublicChannel) return 0;
    
        const auto channel = handle - SkyBridge::LastPublicChannel;
    
    
        return claims[channel].handle == handle ? channel : 0;
    }

    
    
    // Registre antes de começar a escutar, inclusive com o Bridge desligado.
    // A primeira regra compatível define a prioridade e se um anúncio novo pode ligar o Bridge.
    bool AddReceiveRule(SkyBridge::ChannelHandle handle, const SkyBridge::ReceiveRule* rule)
    {
        const auto channel = ClaimedChannel(handle);
    
    
        if (!channel || !rule || !rule->kind || rule->kind > SkyBridge::MaxKind ||
            rule->priority > Priority::Critical || rule->mask > SkyBridge::PayloadMask ||
            (rule->value & ~rule->mask) || rule->wake > 1) return false;
    
    
        auto& rules = claims[channel].rules;
    
    
        if (std::ranges::any_of(rules, [&](const auto& existing) {
            return existing.kind == rule->kind && existing.mask == rule->mask && existing.value == rule->value &&
                existing.priority == rule->priority && existing.wake == rule->wake;
        })) return true;
    
    
        if (rules.size() >= 32) return false;
        rules.push_back(*rule);
        return true;
    }

    
    
    // Indica uso real de uma sessão e renova o relógio do desligamento automático.
    void MarkActivity(SkyBridge::ChannelHandle handle)
    {
        if (ClaimedChannel(handle) && Active()) lastActivity = diagnostics::Clock::now();
    }

    
    
    // Consulta se há vaga na fila local. Send ainda valida os campos da mensagem.
    bool Ready(SkyBridge::ChannelHandle handle)
    {
        const auto channel = ClaimedChannel(handle);
    
        return channel && BridgeStatus() == SkyBridge::Status::Active &&
            channels[channel].pending.size() < SkyBridge::SendCapacity;
    }

    
    
    // Copia a mensagem para a fila. Queued significa aceitação local; para confirmar
    // entrega, defina uma mensagem de resposta no protocolo do seu mod.
    SkyBridge::SendResult Send(SkyBridge::ChannelHandle handle, const SkyBridge::Message* message,
        const SkyBridge::SendOptions* options)
    {
    
        using Result = SkyBridge::SendResult;
    
        const auto channel = ClaimedChannel(handle);
    
    
        if (!channel) return Result::InvalidChannel;
    
    
        const auto priority = options ? options->priority : Priority::Normal;
    
    
        if (!message || !message->kind || message->kind > SkyBridge::MaxKind || !message->session ||
            message->session > SkyBridge::MaxSession || message->data > SkyBridge::PayloadMask ||
            priority > Priority::Critical) return Result::InvalidPacket;
    
    
        if (BridgeStatus() != SkyBridge::Status::Active) return Result::Inactive;
    
        auto& pending = channels[channel].pending;
    
    
        if (pending.size() >= SkyBridge::SendCapacity) {
            if (diagnostics::Enabled()) diagnostics::log->info("TX queue full channel={} session={}", channel, message->session);
            return Result::QueueFull;
        }
    
    
        const auto actor = options ? options->distanceActor : 0;
    
        pending.push_back({{message->kind, message->session, 0, actor, message->data}, diagnostics::Clock::now(), priority});
    
        return Result::Queued;
    }

    
    
    // Remove um pacote recebido. Em um tick, você pode chamar até retornar false.
    // O campo actor é o FormID local do remetente no cliente receptor.
    bool Receive(SkyBridge::ChannelHandle handle, SkyBridge::ReceivedPacket* packet)
    {
        const auto channel = ClaimedChannel(handle);
    
        if (!Active() || !channel || !packet || channels[channel].inbox.empty()) return false;
    
    
        auto& inbox = channels[channel].inbox;
    
        const auto* player = RE::PlayerCharacter::GetSingleton();
        const auto best = player ? BestPacket(channel, inbox, *player, diagnostics::Clock::now()) : inbox.begin();
    
        *packet = best->packet;
        inbox.erase(best);
    
    
        return true;
    }

    
    
    // Limpa pacotes pendentes e não lidos. Sessão zero seleciona todo o canal.
    // Um pacote cuja pose já começou a ser transmitida pode terminar normalmente.
    void Clear(SkyBridge::ChannelHandle handle, std::uint32_t session)
    {
    
        const auto channel = ClaimedChannel(handle);
    
    
        if (!channel || session > SkyBridge::MaxSession) return;
    
    
        if (!session) {
            channels[channel] = {};
        } else {
    
            const auto matches = [session](const auto& entry) { return entry.packet.session == session; };
    
            std::erase_if(channels[channel].pending, matches);
            std::erase_if(channels[channel].inbox, matches);
        }
    }

    
    
    // Informe coordenadas em unidades do Skyrim e atualize-as enquanto o objeto estiver ativo.
    // Use ator zero para uma posição geral da sessão ou o FormID local do dono remoto.
    bool SetSessionPosition(std::uint32_t handle, std::uint32_t session, std::uint32_t actor, float x, float y, float z)
    {
        const auto channel = ClaimedChannel(handle);
    
    
        if (!channel || !session || session > 65535 || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
            return false;
    
    
        auto* position = TrackPosition(channel, session, actor, diagnostics::Clock::now());
    
    
        if (!position) return false;
        position->coordinates = {x, y, z};
    
    
        return true;
    }

    // Agrupa anúncios repetidos pela combinação de remetente, canal e sessão.
    // A combinação volta a ser nova depois que a entrada expira sem repetições.
    bool FreshAnnouncement(std::uint32_t actor, const transport::Packet& packet, Time now)
    {
        const auto key = (std::uint64_t{actor} << 24) | (std::uint64_t{packet.channel} << 16) | packet.session;
    
    
        if (auto found = announcements.find(key); found != announcements.end()) {
            found->second = now;
            return false;
        }
    
    
        if (announcements.size() >= 1024) return false;
    
        announcements.emplace(key, now);
    
        return true;
    }

    
    
    // A cada chamada na thread do jogo, recolhe poses recebidas, aplica as regras
    // do consumidor e escolhe um pacote de saída quando o transporte está livre.
    void Pump()
    {
        if (diagnostics::Enabled()) diagnostics::Summarize(diagnostics::Clock::now());
    
        if (!Active() && !passiveListening) return;
    
    
        const auto now = diagnostics::Clock::now();
    
    
        if (now >= nextAnnouncementCleanup) {
            std::erase_if(announcements, [&](const auto& entry) { return now - entry.second > 2min; });
            std::erase_if(positions, [&](const auto& entry) { return now - entry.second.seen > 2min; });
            nextAnnouncementCleanup = now + 10s;
        }
    
    
        transport::Tick([now](std::uint32_t actor, transport::Packet packet) {
    
            const auto& claim = claims[packet.channel];
    
            if (!claim.handle) return;
    
    
            const auto rule = std::ranges::find_if(claim.rules, [&](const auto& item) {
                return item.kind == packet.kind && (packet.data & item.mask) == item.value;
            });
    
    
            const bool matched = rule != claim.rules.end();
            const bool fresh = matched && rule->wake && FreshAnnouncement(actor, packet, now);
    
    
            if (!Active()) {
                if (!passiveListening || !fresh) return;
                bridgeEnabled = true;
                lastActivity = now;
                if (diagnostics::Enabled()) diagnostics::log->info(
                    "SkyBridge woke for nearby announcement channel={} session={}", packet.channel, packet.session);
            }
    
    
            auto& inbox = channels[packet.channel].inbox;
            if (inbox.size() >= SkyBridge::ReceiveCapacity) {
                if (diagnostics::Enabled()) diagnostics::log->info("RX queue full channel={} dropped_session={}",
                    packet.channel, inbox.front().packet.session);
                inbox.pop_front();
            }
    
    
            packet.actor = actor;
            inbox.push_back({packet, now, matched ? rule->priority : Priority::Normal});
        });
    
    
        if (!Active()) return;
    
        if (autoOff && diagnostics::Clock::now() - lastActivity >= std::chrono::minutes(idleMinutes.load())) {
            if (diagnostics::Enabled()) diagnostics::log->info("SkyBridge turned off after {} minutes of inactivity", idleMinutes.load());
            SetBridgeEnabled(false);
            return;
        }
    
        const auto player = RE::PlayerCharacter::GetSingleton();
    
    
        if (!player || !player->Get3D(false) || !player->GetParentCell() ||
            player->IsDead() || !transport::Ready()) return;
    
    
        unsigned selected{};
    
    
        std::deque<QueuedPacket>::iterator best;
    
    
        for (unsigned i = 0; i < SkyBridge::LastPublicChannel; ++i) {
    
            const auto channel = (lastChannel + i) % SkyBridge::LastPublicChannel + 1;
    
            auto& pending = channels[channel].pending;
    
    
            if (pending.empty()) continue;
    
    
            const auto candidate = BestPacket(channel, pending, *player, now);
    
    
            if (!selected || QueueRank(channel, *candidate, *player, now) > QueueRank(selected, *best, *player, now)) {
                selected = channel;
                best = candidate;
            }
        }
    
    
        if (selected && transport::Transmit({best->packet, selected})) {
    
            if (diagnostics::Enabled()) diagnostics::log->info(
                "TX schedule channel={} session={} type={} class={} band={} waited_ms={}", selected,
                best->packet.session, best->packet.kind, static_cast<unsigned>(best->priority),
                DistanceBand(selected, best->packet, *player),
                std::chrono::duration_cast<std::chrono::milliseconds>(now - best->queued).count());
    
    
            channels[selected].pending.erase(best);
            lastChannel = selected;
        }
    }

    
    
    // A thread auxiliar apenas agenda tarefas SKSE. As filas, o acesso à pose e
    // as chamadas do SDK pertencem à thread do jogo.
    void Message(SKSE::MessagingInterface::Message* message)
    {
        switch (message->type) {
    
    
        case SKSE::MessagingInterface::kDataLoaded:
    
            diagnostics::RegisterMenu();
        
            std::thread([] {
                for (;;) {
                    std::this_thread::sleep_for(8ms);
                    if (gameLoaded && (bridgeEnabled || passiveListening || diagnostics::enabled) && !scheduled.exchange(true)) SKSE::GetTaskInterface()->AddTask([] {
                        if (gameLoaded) Pump();
                        scheduled = false;
                    });
                }
            }).detach();
        
            break;
    
    
        case SKSE::MessagingInterface::kPreLoadGame:
    
        case SKSE::MessagingInterface::kNewGame:
            
            gameLoaded = false;
            
            ResetBridge();
            
            announcements.clear();
            nextAnnouncementCleanup = {};
            
            if (message->type == SKSE::MessagingInterface::kPreLoadGame) break;
            [[fallthrough]];
        
        case SKSE::MessagingInterface::kPostLoadGame:
        
            bridgeEnabled = startOnLoad.load();
            lastActivity = diagnostics::Clock::now();
            gameLoaded = true;
            
            break;
        
        default: break;
        }
    }
}


void diagnostics::RegisterOnlineMenu(HMODULE module, void (*add)(const char*, void (__stdcall*)()))
{
    onlineButton = reinterpret_cast<decltype(onlineButton)>(GetProcAddress(module, "igButton"));
    
    sameLine = reinterpret_cast<decltype(sameLine)>(GetProcAddress(module, "igSameLine"));
    
    statusText = reinterpret_cast<decltype(statusText)>(GetProcAddress(module, "igTextColored"));
    
    wrappedText = reinterpret_cast<decltype(wrappedText)>(GetProcAddress(module, "igTextWrapped"));
    
    sliderInt = reinterpret_cast<decltype(sliderInt)>(GetProcAddress(module, "igSliderInt"));
    
    
    if (onlineButton && sameLine && statusText && wrappedText) add("SkyBridge/Online", DrawOnline);
    
    add("SkyBridge/Translations", DrawTranslations);
}


// Entrada única da ABI pública. Consumidores usam SkyBridge::Get(), em API.h.
// O wrapper verifica a versão e o tamanho da tabela antes de retornar o SDK.
extern "C" __declspec(dllexport) const SkyBridge::API* SkyBridge_RequestAPI(std::uint32_t version)
{
    static const SkyBridge::API api{SkyBridge::AbiVersion, sizeof(SkyBridge::API), RegisterChannel,
        AddReceiveRule, BridgeStatus, RequestEnableForSend, MarkActivity, Ready, Send, Receive, Clear, SetSessionPosition};
    
    
    return version == SkyBridge::AbiVersion ? &api : nullptr;
}

//
//
//
//
//
//
SKSEPluginLoad(const SKSE::LoadInterface* skse)
{
    SKSE::Init(skse);
    
    diagnostics::Init();
    
    
    startOnLoad = GetPrivateProfileIntW(L"Online", L"StartOnLoad", 0, diagnostics::ini.c_str()) != 0;
    enableOnSend = GetPrivateProfileIntW(L"Online", L"EnableOnSend", 1, diagnostics::ini.c_str()) != 0;
    passiveListening = GetPrivateProfileIntW(L"Online", L"PassiveListening", 1, diagnostics::ini.c_str()) != 0;
    autoOff = GetPrivateProfileIntW(L"Online", L"AutoOff", 0, diagnostics::ini.c_str()) != 0;
    
    
    idleMinutes = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Online", L"IdleMinutes", 5,
        diagnostics::ini.c_str())), 1, 60);
    
    
    return SKSE::GetMessagingInterface()->RegisterListener(Message);
}
