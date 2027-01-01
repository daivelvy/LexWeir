pragma Singleton
import QtQuick

QtObject {
    // Palette aligned with LexWeir Studio MVP 1.1 prototype baseline (Magpie dark card style)
    readonly property color bgApp: "#0f1117"
    readonly property color bgSidebar: "#141720"
    readonly property color bgSurface: "#1a1e2a"
    readonly property color bgSurface2: "#212636"
    readonly property color bgHover: "#272d40"
    readonly property color bgInput: "#12151e"
    readonly property color bgInputDisabled: "#141722"
    readonly property color bgCode: "#0b0e15"
    readonly property color bgPreview: "#0d1322"

    readonly property color border: "#2a3042"
    readonly property color borderStrong: "#394158"

    readonly property color textPrimary: "#eef1f7"
    readonly property color textSecondary: "#9aa4bc"
    readonly property color textMuted: "#66708a"

    readonly property color accent: "#5b8cff"
    readonly property color accentSoft: "#245b8cff"
    readonly property color accentText: "#9ec0ff"

    readonly property color green: "#34d399"
    readonly property color greenSoft: "#2134d399"
    readonly property color greenBorder: "#4d34d399"

    readonly property color blue: "#60a5fa"
    readonly property color blueSoft: "#2460a5fa"
    readonly property color blueBorder: "#4d60a5fa"

    readonly property color amber: "#fbbf24"
    readonly property color amberSoft: "#24fbbf24"
    readonly property color amberBorder: "#59fbbf24"

    readonly property color orange: "#fb923c"
    readonly property color orangeSoft: "#26fb923c"
    readonly property color orangeBorder: "#66fb923c"

    readonly property color purple: "#c084fc"
    readonly property color purpleSoft: "#26c084fc"
    readonly property color purpleBorder: "#59c084fc"

    readonly property color slate: "#64748b"

    readonly property color red: "#f87171"
    readonly property color redSoft: "#26f87171"
    readonly property color redBorder: "#66f87171"
    readonly property color redSolid: "#dc2626"
    readonly property color redTextLight: "#fecaca"

    readonly property color indigo: "#818cf8"
    readonly property color indigoSoft: "#29818cf8"
    readonly property color indigoBorder: "#59818cf8"
    readonly property color indigoText: "#c7d2fe"

    readonly property string fontMono: Qt.platform.os === "osx" ? "Menlo" : "Monospace"

    function tierBg(tierId) {
        if (tierId === "local_private") return greenSoft
        if (tierId === "enterprise_zdr") return blueSoft
        if (tierId === "personal_paid") return amberSoft
        return purpleSoft
    }

    function tierFg(tierId) {
        if (tierId === "local_private") return green
        if (tierId === "enterprise_zdr") return blue
        if (tierId === "personal_paid") return amber
        return purple
    }

    function tierBorder(tierId) {
        if (tierId === "local_private") return greenBorder
        if (tierId === "enterprise_zdr") return blueBorder
        if (tierId === "personal_paid") return amberBorder
        return purpleBorder
    }
}
