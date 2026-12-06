#pragma once

#include <array>

namespace translations
{
    struct Text
    {
        const char* code;
        const char* turnOn;
        const char* turnOff;
        const char* statusOn;
        const char* statusOff;
        const char* description;
        const char* autoOff;
        const char* timeout;
        const char* minutes;
        const char* startOnLoad;
        const char* enableOnSend;
        const char* debugLogs;
        const char* selectLanguage;
    };

    inline constexpr std::array languages{
        Text{"EN", "Turn On", "Turn Off", "SkyBridge on", "SkyBridge off",
            "SkyBridge finds game tables shared by other players and receives updates. Turn it off to stop the finger movements used for communication and stop receiving updates. Turn it back on whenever you want.",
            "Turn off automatically after inactivity", "Inactivity timeout", "%d min",
            "Start when the game loads", "Turn On SkyBridge when I Send events", "Debug Logs", "Interface language"},
        Text{"PT-BR", "Ligar", "Desligar", "SkyBridge ligado", "SkyBridge desligado",
            "O SkyBridge procura mesas compartilhadas por outros jogadores e recebe atualizações. Desligue para parar os movimentos dos dedos usados na comunicação e deixar de receber atualizações. Religue quando quiser.",
            "Desligar automaticamente após inatividade", "Tempo de inatividade", "%d min",
            "Iniciar ao carregar o jogo", "Ligar o SkyBridge quando eu enviar eventos", "Logs de diagnóstico", "Idioma da interface"},
        Text{"ES", "Activar", "Desactivar", "SkyBridge activado", "SkyBridge desactivado",
            "SkyBridge busca mesas compartidas por otros jugadores y recibe actualizaciones. Desactívalo para detener los movimientos de los dedos usados en la comunicación y dejar de recibir actualizaciones. Vuelve a activarlo cuando quieras.",
            "Desactivar automáticamente por inactividad", "Tiempo de inactividad", "%d min",
            "Iniciar al cargar la partida", "Activar SkyBridge cuando envío eventos", "Registros de diagnóstico", "Idioma de la interfaz"},
        Text{"JP", "オンにする", "オフにする", "SkyBridge オン", "SkyBridge オフ",
            "SkyBridge は他のプレイヤーが共有したゲームテーブルを探し、更新を受信します。オフにすると通信に使う指の動きと更新の受信が止まります。いつでもオンに戻せます。",
            "操作がない場合に自動でオフにする", "自動停止までの時間", "%d 分",
            "ゲーム読み込み時に起動する", "イベント送信時に SkyBridge をオンにする", "デバッグログ", "表示言語"},
        Text{"CH", "开启", "关闭", "SkyBridge 已开启", "SkyBridge 已关闭",
            "SkyBridge 会寻找其他玩家共享的游戏桌并接收更新。关闭后，用于通信的手指动作会停止，也会停止接收更新。你可以随时重新开启。",
            "空闲时自动关闭", "空闲超时时间", "%d 分钟",
            "载入游戏时启动", "发送事件时开启 SkyBridge", "调试日志", "界面语言"},
        Text{"RUS", "Включить", "Выключить", "SkyBridge включён", "SkyBridge выключен",
            "SkyBridge ищет игровые столы, которыми поделились другие игроки, и получает обновления. Отключите его, чтобы прекратить движения пальцев, используемые для связи, и приём обновлений. Его можно снова включить в любой момент.",
            "Автоматически выключать при бездействии", "Время до отключения", "%d мин",
            "Включать при загрузке игры", "Включать SkyBridge при отправке событий", "Журнал отладки", "Язык интерфейса"},
        Text{"FR", "Activer", "Désactiver", "SkyBridge activé", "SkyBridge désactivé",
            "SkyBridge recherche les tables partagées par d’autres joueurs et reçoit des mises à jour. Désactivez-le pour arrêter les mouvements des doigts utilisés pour communiquer et cesser de recevoir ces mises à jour. Vous pouvez le réactiver à tout moment.",
            "Désactiver automatiquement après une période d’inactivité", "Délai d’inactivité", "%d min",
            "Démarrer au chargement de la partie", "Activer SkyBridge quand j’envoie des événements", "Journaux de débogage", "Langue de l’interface"},
        Text{"THAI", "เปิด", "ปิด", "SkyBridge เปิดอยู่", "SkyBridge ปิดอยู่",
            "SkyBridge ค้นหาโต๊ะเกมที่ผู้เล่นคนอื่นแชร์และรับข้อมูลอัปเดต ปิดเพื่อหยุดการขยับนิ้วที่ใช้สื่อสารและหยุดรับข้อมูล คุณสามารถเปิดใหม่ได้ทุกเมื่อ",
            "ปิดอัตโนมัติเมื่อไม่มีการใช้งาน", "ระยะเวลาก่อนปิด", "%d นาที",
            "เริ่มทำงานเมื่อโหลดเกม", "เปิด SkyBridge เมื่อฉันส่งเหตุการณ์", "บันทึกการดีบัก", "ภาษาของอินเทอร์เฟซ"},
    };
    // Same order as languages.
    inline constexpr std::array passiveListening{
        "Passive listening (turn on for new nearby announcements)",
        "Escuta passiva (ligar ao detectar novos anúncios próximos)",
        "Escucha pasiva (activar al detectar nuevos anuncios cercanos)",
        "パッシブ受信（近くの新しい告知でオンにする）",
        "被动监听（发现附近的新公告时开启）",
        "Пассивное прослушивание (включать при новых объявлениях поблизости)",
        "Écoute passive (activer à la détection de nouvelles annonces à proximité)",
        "รับฟังแบบพาสซีฟ (เปิดเมื่อพบประกาศใหม่ใกล้เคียง)",
    };
    static_assert(passiveListening.size() == languages.size());
}
