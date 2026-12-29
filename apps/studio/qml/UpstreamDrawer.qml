import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: drawer
    color: Theme.bgSidebar

    readonly property var item: studio ? studio.selectedUpstream : ({})
    readonly property bool isLocked: Boolean(item.locked)
    readonly property bool isTier3: item.tier === "web_session_sidecar"

    readonly property var tierOptions: [
        { id: "local_private", label: "Tier 0 · 本地 / 内网私有" },
        { id: "enterprise_zdr", label: "Tier 1 · 企业零留存 (ZDR)" },
        { id: "personal_paid", label: "Tier 2 · 个人付费账号池" },
        { id: "web_session_sidecar", label: "Tier 3 · 免费 / Web Sidecar" }
    ]
    readonly property var pluginOptions: [
        { id: "", label: "无（直连外部上游）" },
        { id: "gemini-web", label: "gemini-web (本地 Sidecar 127.0.0.1:4982)" }
    ]
    readonly property var protocolOptions: [
        "openai_chat", "openai_responses", "anthropic_messages", "gemini_generate"
    ]
    readonly property var authOptions: [
        { id: "replace", label: "replace（剥离下游头并替换网关凭证）" },
        { id: "passthrough", label: "passthrough（透传客户端凭证）" },
        { id: "none", label: "none（无鉴权内网模型）" }
    ]

    function indexOfById(list, idVal) {
        for (var i = 0; i < list.length; ++i) {
            if (list[i].id === idVal) return i
        }
        return 0
    }

    Rectangle {
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        width: 1
        color: Theme.borderStrong
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Header
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 48

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 12
                spacing: 8

                Text {
                    text: "编辑上游"
                    color: Theme.textPrimary
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                }
                Text {
                    text: item.id || ""
                    color: Theme.accent
                    font.family: Theme.fontMono
                    font.pixelSize: 13
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
                Rectangle {
                    visible: drawer.isLocked
                    radius: 5
                    color: Theme.indigoSoft
                    border.color: Theme.indigoBorder
                    implicitWidth: 54
                    implicitHeight: 20
                    Text {
                        anchors.centerIn: parent
                        text: "🔒 只读"
                        color: Theme.indigoText
                        font.pixelSize: 11
                    }
                }
                Button {
                    text: "✕"
                    onClicked: studio.selectUpstream("")
                    contentItem: Text {
                        text: parent.text
                        color: Theme.textSecondary
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 5
                        implicitWidth: 26
                        implicitHeight: 26
                        color: parent.hovered ? Theme.bgSurface2 : "transparent"
                    }
                }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.border
            }
        }

        // Scrollable Body
        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth
            clip: true

            ColumnLayout {
                width: drawer.width - 32
                x: 16
                y: 14
                spacing: 12

                // Enterprise Locked Notice
                Rectangle {
                    visible: drawer.isLocked
                    Layout.fillWidth: true
                    radius: 7
                    color: Theme.indigoSoft
                    border.color: Theme.indigoBorder
                    implicitHeight: lockedMsg.implicitHeight + 18
                    Text {
                        id: lockedMsg
                        anchors.fill: parent
                        anchors.margins: 9
                        text: "🔒 该上游由企业策略 [" + (studio && studio.policyBundleName ? studio.policyBundleName : "corp-sec-v4") + "] 下发并强制锁定。你可以查看配置或执行测速，但无法修改连接地址、凭证或删除。"
                        color: "#dbe2ff"
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                    }
                }

                // Section 1: Basic Identity
                Text {
                    text: "基础标识"
                    color: Theme.textMuted
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }

                Text {
                    text: "上游 ID (upstreams[].id)"
                    color: Theme.textSecondary
                    font.pixelSize: 12
                }
                TextField {
                    id: idField
                    Layout.fillWidth: true
                    enabled: !drawer.isLocked
                    text: item.id || ""
                    color: Theme.textPrimary
                    font.family: Theme.fontMono
                    font.pixelSize: 12
                    background: Rectangle {
                        radius: 6
                        color: parent.enabled ? Theme.bgInput : Theme.bgInputDisabled
                        border.color: parent.activeFocus ? Theme.accent : Theme.border
                        implicitHeight: 32
                    }
                    onEditingFinished: {
                        if (item.id && text !== item.id) {
                            studio.updateUpstreamField(item.id, "id", text)
                        }
                    }
                }

                Text {
                    text: "所属信任域 (trust_tier)"
                    color: Theme.textSecondary
                    font.pixelSize: 12
                }
                ComboBox {
                    id: tierCombo
                    Layout.fillWidth: true
                    enabled: !drawer.isLocked
                    model: drawer.tierOptions
                    textRole: "label"
                    currentIndex: drawer.indexOfById(drawer.tierOptions, item.tier)
                    onActivated: function(idx) {
                        var target = drawer.tierOptions[idx].id
                        if (studio.isUpstreamTierOptionDisabled(item.id, target)) {
                            currentIndex = drawer.indexOfById(drawer.tierOptions, item.tier)
                            studio.requestUpstreamTierChange(item.id, target)
                            return
                        }
                        studio.requestUpstreamTierChange(item.id, target)
                        currentIndex = drawer.indexOfById(drawer.tierOptions, studio.selectedUpstream.tier)
                    }
                    contentItem: Text {
                        leftPadding: 10
                        rightPadding: 24
                        text: tierCombo.displayText
                        color: tierCombo.enabled ? Theme.textPrimary : Theme.textMuted
                        font.pixelSize: 12
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                    }
                    background: Rectangle {
                        radius: 6
                        color: tierCombo.enabled ? Theme.bgInput : Theme.bgInputDisabled
                        border.color: tierCombo.activeFocus ? Theme.accent : Theme.border
                        implicitHeight: 32
                    }
                    delegate: ItemDelegate {
                        required property var modelData
                        required property int index
                        readonly property bool optDisabled: studio ? studio.isUpstreamTierOptionDisabled(item.id || "", modelData.id) : false
                        width: tierCombo.width
                        enabled: !optDisabled
                        contentItem: Text {
                            text: modelData.label + (optDisabled ? " (仅管理员)" : "")
                            color: optDisabled ? Theme.textMuted : Theme.textPrimary
                            font.pixelSize: 12
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            color: highlighted ? Theme.bgHover : Theme.bgSurface
                        }
                    }
                }

                Text {
                    text: "内置插件托管 (plugin)"
                    color: Theme.textSecondary
                    font.pixelSize: 12
                }
                ComboBox {
                    id: pluginCombo
                    Layout.fillWidth: true
                    enabled: !drawer.isLocked
                    model: drawer.pluginOptions
                    textRole: "label"
                    currentIndex: drawer.indexOfById(drawer.pluginOptions, item.plugin || "")
                    onActivated: function(idx) {
                        studio.updateUpstreamPlugin(item.id, drawer.pluginOptions[idx].id)
                    }
                    contentItem: Text {
                        leftPadding: 10
                        text: pluginCombo.displayText
                        color: pluginCombo.enabled ? Theme.textPrimary : Theme.textMuted
                        font.pixelSize: 12
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                    }
                    background: Rectangle {
                        radius: 6
                        color: pluginCombo.enabled ? Theme.bgInput : Theme.bgInputDisabled
                        border.color: Theme.border
                        implicitHeight: 32
                    }
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: Theme.border }

                // Section 2: Connection & Protocol
                Text {
                    text: "连接与协议"
                    color: Theme.textMuted
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        Text { text: "Host"; color: Theme.textSecondary; font.pixelSize: 12 }
                        TextField {
                            Layout.fillWidth: true
                            enabled: !drawer.isLocked
                            text: item.host || ""
                            color: Theme.textPrimary
                            font.family: Theme.fontMono
                            font.pixelSize: 12
                            background: Rectangle {
                                radius: 6
                                color: parent.enabled ? Theme.bgInput : Theme.bgInputDisabled
                                border.color: parent.activeFocus ? Theme.accent : Theme.border
                                implicitHeight: 32
                            }
                            onEditingFinished: {
                                if (item.id && text !== item.host) studio.updateUpstreamField(item.id, "host", text)
                            }
                        }
                    }
                    ColumnLayout {
                        Layout.preferredWidth: 148
                        spacing: 4
                        Text { text: "Port & TLS"; color: Theme.textSecondary; font.pixelSize: 12 }
                        RowLayout {
                            spacing: 6
                            TextField {
                                Layout.fillWidth: true
                                enabled: !drawer.isLocked
                                text: item.port !== undefined ? String(item.port) : "443"
                                color: Theme.textPrimary
                                font.family: Theme.fontMono
                                font.pixelSize: 12
                                validator: IntValidator { bottom: 1; top: 65535 }
                                background: Rectangle {
                                    radius: 6
                                    color: parent.enabled ? Theme.bgInput : Theme.bgInputDisabled
                                    border.color: parent.activeFocus ? Theme.accent : Theme.border
                                    implicitHeight: 32
                                }
                                onEditingFinished: {
                                    if (item.id) studio.updateUpstreamField(item.id, "port", parseInt(text))
                                }
                            }
                            CheckBox {
                                id: tlsCheck
                                enabled: !drawer.isLocked
                                checked: Boolean(item.tls)
                                text: "TLS"
                                indicator: Rectangle {
                                    implicitWidth: 16
                                    implicitHeight: 16
                                    y: (tlsCheck.height - height) / 2
                                    radius: 4
                                    color: tlsCheck.checked ? Theme.accent : Theme.bgInput
                                    border.color: tlsCheck.checked ? Theme.accent : Theme.borderStrong
                                    Text {
                                        visible: tlsCheck.checked
                                        anchors.centerIn: parent
                                        text: "✓"
                                        color: "#091124"
                                        font.pixelSize: 11
                                        font.weight: Font.Bold
                                    }
                                }
                                contentItem: Text {
                                    text: parent.text
                                    color: Theme.textSecondary
                                    font.pixelSize: 12
                                    leftPadding: parent.indicator.width + 6
                                    verticalAlignment: Text.AlignVCenter
                                }
                                onToggled: studio.updateUpstreamField(item.id, "tls", checked)
                            }
                        }
                    }
                }

                Text {
                    text: "Base Path (base_path_prefix)"
                    color: Theme.textSecondary
                    font.pixelSize: 12
                }
                TextField {
                    Layout.fillWidth: true
                    enabled: !drawer.isLocked
                    text: item.basePathPrefix || ""
                    color: Theme.textPrimary
                    font.family: Theme.fontMono
                    font.pixelSize: 12
                    background: Rectangle {
                        radius: 6
                        color: parent.enabled ? Theme.bgInput : Theme.bgInputDisabled
                        border.color: parent.activeFocus ? Theme.accent : Theme.border
                        implicitHeight: 32
                    }
                    onEditingFinished: {
                        if (item.id && text !== item.basePathPrefix) {
                            studio.updateUpstreamField(item.id, "basePathPrefix", text)
                        }
                    }
                }

                Text {
                    text: "上游协议 (protocol)"
                    color: Theme.textSecondary
                    font.pixelSize: 12
                }
                ComboBox {
                    id: protoCombo
                    Layout.fillWidth: true
                    enabled: !drawer.isLocked
                    model: drawer.protocolOptions
                    currentIndex: Math.max(0, drawer.protocolOptions.indexOf(item.protocol || "openai_chat"))
                    onActivated: function(idx) {
                        studio.updateUpstreamField(item.id, "protocol", drawer.protocolOptions[idx])
                    }
                    contentItem: Text {
                        leftPadding: 10
                        text: protoCombo.displayText
                        color: protoCombo.enabled ? Theme.textPrimary : Theme.textMuted
                        font.family: Theme.fontMono
                        font.pixelSize: 12
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        color: protoCombo.enabled ? Theme.bgInput : Theme.bgInputDisabled
                        border.color: Theme.border
                        implicitHeight: 32
                    }
                }

                Text {
                    text: "工具调用模式 (tool_mode)"
                    color: Theme.textSecondary
                    font.pixelSize: 12
                }
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: 32
                    radius: 6
                    color: Theme.bgInput
                    border.color: Theme.border

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 2
                        spacing: 2

                        Button {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            enabled: !drawer.isLocked
                            text: "native"
                            onClicked: studio.updateUpstreamField(item.id, "toolMode", "native")
                            contentItem: Text {
                                text: parent.text
                                color: item.toolMode === "native" ? Theme.textPrimary : Theme.textSecondary
                                font.pixelSize: 12
                                font.weight: item.toolMode === "native" ? Font.DemiBold : Font.Normal
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 4
                                color: item.toolMode === "native" ? Theme.bgSurface2 : "transparent"
                            }
                        }

                        Button {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            enabled: !drawer.isLocked
                            text: "xml_shim (PromptToolShim)"
                            onClicked: studio.updateUpstreamField(item.id, "toolMode", "xml_shim")
                            contentItem: Text {
                                text: parent.text
                                color: item.toolMode === "xml_shim" ? Theme.textPrimary : Theme.textSecondary
                                font.pixelSize: 12
                                font.weight: item.toolMode === "xml_shim" ? Font.DemiBold : Font.Normal
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 4
                                color: item.toolMode === "xml_shim" ? Theme.bgSurface2 : "transparent"
                            }
                        }
                    }
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: Theme.border }

                // Section 3: Write-Only Credentials
                Text {
                    text: "鉴权与凭证（只写不回显）"
                    color: Theme.textMuted
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }

                RowLayout {
                    Layout.fillWidth: true
                    Text { text: "鉴权模式"; color: Theme.textSecondary; font.pixelSize: 12; Layout.fillWidth: true }
                    Text {
                        visible: drawer.isTier3
                        text: "🔒 Tier 3 强制 replace"
                        color: "#a5b4fc"
                        font.pixelSize: 11
                    }
                }
                ComboBox {
                    id: authCombo
                    Layout.fillWidth: true
                    enabled: !drawer.isLocked && !drawer.isTier3
                    model: drawer.authOptions
                    textRole: "label"
                    currentIndex: drawer.indexOfById(drawer.authOptions, item.authMode || "replace")
                    onActivated: function(idx) {
                        studio.updateUpstreamField(item.id, "authMode", drawer.authOptions[idx].id)
                    }
                    contentItem: Text {
                        leftPadding: 10
                        text: authCombo.displayText
                        color: authCombo.enabled ? Theme.textPrimary : Theme.textMuted
                        font.pixelSize: 12
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                    }
                    background: Rectangle {
                        radius: 6
                        color: authCombo.enabled ? Theme.bgInput : Theme.bgInputDisabled
                        border.color: Theme.border
                        implicitHeight: 32
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    Text { text: "当前凭证掩码"; color: Theme.textSecondary; font.pixelSize: 12; Layout.fillWidth: true }
                    Text {
                        text: item.credMask || "未配置"
                        color: Theme.textPrimary
                        font.family: Theme.fontMono
                        font.pixelSize: 12
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6

                    TextField {
                        id: secretInput
                        Layout.fillWidth: true
                        enabled: !drawer.isLocked
                        echoMode: TextInput.Password
                        placeholderText: "输入新 API Key / Cookie（写入 Keychain）"
                        placeholderTextColor: Theme.textMuted
                        color: Theme.textPrimary
                        font.pixelSize: 12
                        background: Rectangle {
                            radius: 6
                            color: parent.enabled ? Theme.bgInput : Theme.bgInputDisabled
                            border.color: parent.activeFocus ? Theme.accent : Theme.border
                            implicitHeight: 32
                        }
                    }

                    Button {
                        enabled: !drawer.isLocked && secretInput.text.length > 0
                        text: "写入"
                        onClicked: {
                            var kind = drawer.isTier3 ? "cookie" : "api_key"
                            if (studio.saveUpstreamCredential(item.id, kind, secretInput.text)) {
                                secretInput.text = ""
                            }
                        }
                        contentItem: Text {
                            text: parent.text
                            color: Theme.textPrimary
                            font.pixelSize: 12
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6
                            implicitWidth: 48
                            implicitHeight: 32
                            color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                            border.color: Theme.borderStrong
                        }
                    }

                    Button {
                        visible: drawer.isTier3
                        enabled: !drawer.isLocked
                        text: "剪贴板"
                        onClicked: studio.importCookieFromClipboard(item.id)
                        contentItem: Text {
                            text: parent.text
                            color: Theme.textPrimary
                            font.pixelSize: 12
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6
                            implicitWidth: 56
                            implicitHeight: 32
                            color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                            border.color: Theme.borderStrong
                        }
                    }
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: Theme.border }

                // Section 4: Pooling & Cooldown
                Text {
                    text: "池化与限流冷却"
                    color: Theme.textMuted
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        Text { text: "轮询权重 (weight)"; color: Theme.textSecondary; font.pixelSize: 12 }
                        TextField {
                            Layout.fillWidth: true
                            enabled: !drawer.isLocked
                            text: item.weight !== undefined ? String(item.weight) : "100"
                            color: Theme.textPrimary
                            font.family: Theme.fontMono
                            font.pixelSize: 12
                            validator: IntValidator { bottom: 1; top: 10000 }
                            background: Rectangle {
                                radius: 6
                                color: parent.enabled ? Theme.bgInput : Theme.bgInputDisabled
                                border.color: parent.activeFocus ? Theme.accent : Theme.border
                                implicitHeight: 32
                            }
                            onEditingFinished: {
                                if (item.id) studio.updateUpstreamField(item.id, "weight", parseInt(text))
                            }
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        Text { text: "429 冷却秒数"; color: Theme.textSecondary; font.pixelSize: 12 }
                        TextField {
                            Layout.fillWidth: true
                            enabled: !drawer.isLocked
                            text: item.cooldownSec !== undefined ? String(item.cooldownSec) : "60"
                            color: Theme.textPrimary
                            font.family: Theme.fontMono
                            font.pixelSize: 12
                            validator: IntValidator { bottom: 0; top: 86400 }
                            background: Rectangle {
                                radius: 6
                                color: parent.enabled ? Theme.bgInput : Theme.bgInputDisabled
                                border.color: parent.activeFocus ? Theme.accent : Theme.border
                                implicitHeight: 32
                            }
                            onEditingFinished: {
                                if (item.id) studio.updateUpstreamField(item.id, "cooldownSec", parseInt(text))
                            }
                        }
                    }
                }

                Item { Layout.preferredHeight: 16 }
            }
        }

        // Footer
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 50
            color: Theme.bgSidebar

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                height: 1
                color: Theme.border
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16

                Button {
                    enabled: !drawer.isLocked
                    text: "删除上游"
                    onClicked: studio.deleteUpstream(item.id)
                    contentItem: Text {
                        text: parent.text
                        color: Theme.red
                        opacity: parent.enabled ? 1.0 : 0.45
                        font.pixelSize: 12
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        implicitWidth: 80
                        implicitHeight: 28
                        color: Theme.redSoft
                        border.color: Theme.redBorder
                    }
                }

                Item { Layout.fillWidth: true }

                Button {
                    text: "⚡ 立即测速"
                    onClicked: studio.probeUpstream(item.id)
                    contentItem: Text {
                        text: parent.text
                        color: Theme.textPrimary
                        font.pixelSize: 12
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        implicitWidth: 90
                        implicitHeight: 28
                        color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                        border.color: Theme.borderStrong
                    }
                }
            }
        }
    }
}
