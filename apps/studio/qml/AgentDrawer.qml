import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: agentDrawer
    color: Theme.bgSidebar

    readonly property var item: studio ? studio.selectedAgent : ({})
    readonly property bool isEnt: Boolean(studio && studio.enterpriseMode)
    readonly property bool isBlocked: Boolean(item.enterpriseBlocked)
    readonly property var livePreview: item.livePreview || ({})

    readonly property var allTiers: [
        { id: "local_private", label: "Tier 0 本地" },
        { id: "enterprise_zdr", label: "Tier 1 企业ZDR" },
        { id: "personal_paid", label: "Tier 2 个人付费" },
        { id: "web_session_sidecar", label: "Tier 3 Web池" }
    ]
    readonly property var confMinOptions: [
        { id: "local_private", label: "Tier 0 · 仅本地/内网私有" },
        { id: "enterprise_zdr", label: "Tier 1 · 企业零留存 (ZDR) 及以上" }
    ]
    readonly property var effortOptions: ["", "low", "medium", "high", "xhigh"]

    function upstreamOptionsList() {
        var ups = studio ? studio.upstreams : []
        var out = []
        for (var i = 0; i < ups.length; ++i) {
            var u = ups[i]
            var dis = studio.isAgentTierOptionDisabled(item.id || "", u.tier)
            out.push({
                id: u.id,
                tier: u.tier,
                disabled: dis,
                label: u.id + (u.enabled ? "" : " (已停用)") + (dis ? " (企业受限)" : "")
            })
        }
        return out
    }

    function currentUpstreamIndex(opts) {
        for (var i = 0; i < opts.length; ++i) {
            if (opts[i].id === item.defaultUpstream) return i
        }
        return -1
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

        // Drawer Header
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 48

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 12
                spacing: 8

                Text {
                    text: item.name || ""
                    color: Theme.textPrimary
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                }
                Text {
                    text: item.id ? ("/agent/" + item.id) : ""
                    color: Theme.textMuted
                    font.family: Theme.fontMono
                    font.pixelSize: 12
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }
                Button {
                    text: "✕"
                    onClicked: studio.selectAgent("")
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

        // Dual Tabs Header
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 38

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 16

                Item {
                    Layout.fillHeight: true
                    implicitWidth: routeTabTxt.implicitWidth + 8
                    Text {
                        id: routeTabTxt
                        anchors.centerIn: parent
                        text: "路由与思考映射"
                        color: (studio && studio.agentDrawerTab === "route") ? Theme.accent : Theme.textSecondary
                        font.pixelSize: 12
                        font.weight: (studio && studio.agentDrawerTab === "route") ? Font.DemiBold : Font.Medium
                    }
                    Rectangle {
                        visible: studio && studio.agentDrawerTab === "route"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 2
                        color: Theme.accent
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: studio.setAgentDrawerTab("route")
                    }
                }

                Item {
                    Layout.fillHeight: true
                    implicitWidth: attachTabTxt.implicitWidth + 8
                    Text {
                        id: attachTabTxt
                        anchors.centerIn: parent
                        text: {
                            var modeTxt = "Wrap"
                            if (item.attachMode === "drift") modeTxt = "⚠️ 漂移"
                            else if (item.attachMode === "managed") modeTxt = "已托管"
                            return "接入方式 (" + modeTxt + ")"
                        }
                        color: (studio && studio.agentDrawerTab === "attach") ? Theme.accent : Theme.textSecondary
                        font.pixelSize: 12
                        font.weight: (studio && studio.agentDrawerTab === "attach") ? Font.DemiBold : Font.Medium
                    }
                    Rectangle {
                        visible: studio && studio.agentDrawerTab === "attach"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 2
                        color: Theme.accent
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: studio.setAgentDrawerTab("attach")
                    }
                }

                Item { Layout.fillWidth: true }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.border
            }
        }

        // Scrollable Tab Body
        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth
            clip: true

            // TAB 1: Route & Reasoning Mapping
            ColumnLayout {
                visible: !studio || studio.agentDrawerTab === "route"
                width: agentDrawer.width - 32
                x: 16
                y: 14
                spacing: 11

                Rectangle {
                    visible: agentDrawer.isBlocked
                    Layout.fillWidth: true
                    radius: 7
                    color: Theme.redSoft
                    border.color: Theme.redBorder
                    implicitHeight: blockedCallout.implicitHeight + 18
                    Text {
                        id: blockedCallout
                        anchors.fill: parent
                        anchors.margins: 9
                        text: "🔒 企业策略 [corp-sec-v4] 禁止使用未审批客户端 " + (item.name || "") + "。"
                        color: Theme.redTextLight
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                    }
                }

                Rectangle {
                    visible: agentDrawer.isEnt && !agentDrawer.isBlocked
                    Layout.fillWidth: true
                    radius: 7
                    color: Theme.indigoSoft
                    border.color: Theme.indigoBorder
                    implicitHeight: entInfoCallout.implicitHeight + 18
                    Text {
                        id: entInfoCallout
                        anchors.fill: parent
                        anchors.margins: 9
                        text: "🔒 企业模式（Constrained）：你可在授权信任域内自由切换上游与模型，但高敏最低要求与思考上限由企业锁定。"
                        color: "#dbe2ff"
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                    }
                }

                Text {
                    text: "上游与信任域路由"
                    color: Theme.textMuted
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }

                Text {
                    text: "默认上游 (default_upstream)"
                    color: Theme.textSecondary
                    font.pixelSize: 12
                }
                ComboBox {
                    id: defaultUpCombo
                    Layout.fillWidth: true
                    enabled: !agentDrawer.isBlocked
                    readonly property var opts: agentDrawer.upstreamOptionsList()
                    model: opts
                    textRole: "label"
                    currentIndex: agentDrawer.currentUpstreamIndex(opts)
                    onActivated: function(idx) {
                        var chosen = opts[idx]
                        if (chosen.disabled) {
                            currentIndex = agentDrawer.currentUpstreamIndex(opts)
                        }
                        studio.updateAgentField(item.id, "defaultUpstream", chosen.id)
                    }
                    contentItem: Text {
                        leftPadding: 10
                        text: defaultUpCombo.currentIndex >= 0
                              ? defaultUpCombo.displayText
                              : (item.defaultUpstream || "未选择") + " (悬空)"
                        color: defaultUpCombo.currentIndex >= 0 ? Theme.textPrimary : Theme.red
                        font.family: Theme.fontMono
                        font.pixelSize: 12
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                    }
                    background: Rectangle {
                        radius: 6
                        color: defaultUpCombo.enabled ? Theme.bgInput : Theme.bgInputDisabled
                        border.color: Theme.border
                        implicitHeight: 32
                    }
                    delegate: ItemDelegate {
                        required property var modelData
                        width: defaultUpCombo.width
                        enabled: !modelData.disabled
                        contentItem: Text {
                            text: modelData.label
                            color: modelData.disabled ? Theme.textMuted : Theme.textPrimary
                            font.family: Theme.fontMono
                            font.pixelSize: 12
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            color: highlighted ? Theme.bgHover : Theme.bgSurface
                        }
                    }
                }

                Text {
                    text: "普通流量允许的信任域 (allowed_tiers)"
                    color: Theme.textSecondary
                    font.pixelSize: 12
                }
                GridLayout {
                    Layout.fillWidth: true
                    columns: 2
                    columnSpacing: 6
                    rowSpacing: 6

                    Repeater {
                        model: agentDrawer.allTiers
                        delegate: Rectangle {
                            required property var modelData
                            readonly property bool optLocked: studio ? studio.isAgentTierOptionDisabled(item.id || "", modelData.id) : false
                            readonly property bool isChecked: item.allowedTiers ? item.allowedTiers.indexOf(modelData.id) >= 0 : false

                            Layout.fillWidth: true
                            implicitHeight: 30
                            radius: 6
                            opacity: optLocked ? 0.45 : 1.0
                            color: Theme.bgInput
                            border.color: Theme.border

                            CheckBox {
                                id: tierCheck
                                anchors.fill: parent
                                anchors.leftMargin: 8
                                enabled: !optLocked
                                checked: isChecked
                                text: modelData.label
                                indicator: Rectangle {
                                    implicitWidth: 15
                                    implicitHeight: 15
                                    y: (tierCheck.height - height) / 2
                                    radius: 4
                                    color: tierCheck.checked ? Theme.accent : Theme.bgSurface
                                    border.color: tierCheck.checked ? Theme.accent : Theme.borderStrong
                                    Text {
                                        visible: tierCheck.checked
                                        anchors.centerIn: parent
                                        text: "✓"
                                        color: "#091124"
                                        font.pixelSize: 10
                                        font.weight: Font.Bold
                                    }
                                }
                                contentItem: Text {
                                    text: parent.text
                                    color: Theme.textPrimary
                                    font.pixelSize: 12
                                    leftPadding: parent.indicator.width + 6
                                    verticalAlignment: Text.AlignVCenter
                                }
                                onToggled: studio.toggleAgentAllowedTier(item.id, modelData.id, checked)
                            }
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    Text {
                        text: "高敏流量 (@confidential) 最低要求"
                        color: Theme.textSecondary
                        font.pixelSize: 12
                        Layout.fillWidth: true
                    }
                    Text {
                        visible: agentDrawer.isEnt
                        text: "🔒 企业锁定"
                        color: "#a5b4fc"
                        font.pixelSize: 11
                    }
                }
                ComboBox {
                    id: confMinCombo
                    Layout.fillWidth: true
                    enabled: !agentDrawer.isEnt && !agentDrawer.isBlocked
                    model: agentDrawer.confMinOptions
                    textRole: "label"
                    currentIndex: item.confidentialMinTier === "local_private" ? 0 : 1
                    onActivated: function(idx) {
                        studio.updateAgentField(item.id, "confidentialMinTier", agentDrawer.confMinOptions[idx].id)
                    }
                    contentItem: Text {
                        leftPadding: 10
                        text: confMinCombo.displayText
                        color: confMinCombo.enabled ? Theme.textPrimary : Theme.textMuted
                        font.pixelSize: 12
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        color: confMinCombo.enabled ? Theme.bgInput : Theme.bgInputDisabled
                        border.color: Theme.border
                        implicitHeight: 32
                    }
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: Theme.border }

                // Reasoning & Model Mapping
                Text {
                    text: "模型与 Reasoning 映射"
                    color: Theme.textMuted
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }

                Text { text: "无条件覆盖模型 (override_model)"; color: Theme.textSecondary; font.pixelSize: 12 }
                TextField {
                    Layout.fillWidth: true
                    enabled: !agentDrawer.isBlocked
                    text: item.overrideModel || ""
                    placeholderText: "留空则透传原 model"
                    placeholderTextColor: Theme.textMuted
                    color: Theme.textPrimary
                    font.family: Theme.fontMono
                    font.pixelSize: 12
                    background: Rectangle {
                        radius: 6
                        color: parent.enabled ? Theme.bgInput : Theme.bgInputDisabled
                        border.color: parent.activeFocus ? Theme.accent : Theme.border
                        implicitHeight: 32
                    }
                    onTextEdited: studio.updateAgentField(item.id, "overrideModel", text)
                }

                Text { text: "仅思考请求覆盖 (reasoning_override_model)"; color: Theme.textSecondary; font.pixelSize: 12 }
                TextField {
                    Layout.fillWidth: true
                    enabled: !agentDrawer.isBlocked
                    text: item.reasoningOverrideModel || ""
                    placeholderText: "如 gemini-3.1-pro-thinking (优先级更高)"
                    placeholderTextColor: Theme.textMuted
                    color: Theme.textPrimary
                    font.family: Theme.fontMono
                    font.pixelSize: 12
                    background: Rectangle {
                        radius: 6
                        color: parent.enabled ? Theme.bgInput : Theme.bgInputDisabled
                        border.color: parent.activeFocus ? Theme.accent : Theme.border
                        implicitHeight: 32
                    }
                    onTextEdited: studio.updateAgentField(item.id, "reasoningOverrideModel", text)
                }

                Text { text: "思考模型后缀 (reasoning_model_suffix)"; color: Theme.textSecondary; font.pixelSize: 12 }
                TextField {
                    Layout.fillWidth: true
                    enabled: !agentDrawer.isBlocked
                    text: item.reasoningModelSuffix || ""
                    placeholderText: "如 @think=high 或 -thinking"
                    placeholderTextColor: Theme.textMuted
                    color: Theme.textPrimary
                    font.family: Theme.fontMono
                    font.pixelSize: 12
                    background: Rectangle {
                        radius: 6
                        color: parent.enabled ? Theme.bgInput : Theme.bgInputDisabled
                        border.color: parent.activeFocus ? Theme.accent : Theme.border
                        implicitHeight: 32
                    }
                    onTextEdited: studio.updateAgentField(item.id, "reasoningModelSuffix", text)
                }

                RowLayout {
                    Layout.fillWidth: true
                    Text {
                        text: "思考档位上限 (reasoning_effort_max)"
                        color: Theme.textSecondary
                        font.pixelSize: 12
                        Layout.fillWidth: true
                    }
                    Text {
                        visible: agentDrawer.isEnt
                        text: "🔒 企业锁定"
                        color: "#a5b4fc"
                        font.pixelSize: 11
                    }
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

                        Repeater {
                            model: agentDrawer.effortOptions
                            delegate: Button {
                                required property string modelData
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                enabled: !agentDrawer.isEnt && !agentDrawer.isBlocked
                                text: modelData.length > 0 ? modelData : "不限"
                                onClicked: studio.updateAgentField(item.id, "reasoningEffortMax", modelData)
                                contentItem: Text {
                                    text: parent.text
                                    color: (item.reasoningEffortMax || "") === modelData ? Theme.textPrimary : Theme.textSecondary
                                    opacity: parent.enabled ? 1.0 : 0.45
                                    font.pixelSize: 11
                                    font.weight: (item.reasoningEffortMax || "") === modelData ? Font.DemiBold : Font.Normal
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 4
                                    color: (item.reasoningEffortMax || "") === modelData ? Theme.bgSurface2 : "transparent"
                                }
                            }
                        }
                    }
                }

                // Live Route Preview Box
                Rectangle {
                    Layout.fillWidth: true
                    radius: 8
                    color: Theme.bgPreview
                    border.color: "#4d5b8cff"
                    implicitHeight: previewCol.implicitHeight + 20

                    ColumnLayout {
                        id: previewCol
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 4

                        Text {
                            text: "实时生效预览 (LIVE ROUTE PREVIEW)"
                            color: Theme.accentText
                            font.pixelSize: 11
                            font.weight: Font.DemiBold
                        }
                        Text {
                            text: "普通请求 → " + (livePreview.normalModel || "")
                            color: Theme.textPrimary
                            font.family: Theme.fontMono
                            font.pixelSize: 12
                            wrapMode: Text.WrapAnywhere
                            Layout.fillWidth: true
                        }
                        Text {
                            text: "带 xhigh 思考请求 → " + (livePreview.reasoningModel || "") + " (" + (livePreview.effortNote || "") + ")"
                            color: "#6ee7b7"
                            font.family: Theme.fontMono
                            font.pixelSize: 12
                            wrapMode: Text.WrapAnywhere
                            Layout.fillWidth: true
                        }
                    }
                }

                Item { Layout.preferredHeight: 18 }
            }

            // TAB 2: Attach Mode (Wrap Zero-Invasion + Reversible Hosting + Drift 3-Way)
            ColumnLayout {
                visible: studio && studio.agentDrawerTab === "attach"
                width: agentDrawer.width - 32
                x: 16
                y: 14
                spacing: 12

                // Drift 3-Way Resolution Banner
                Rectangle {
                    visible: item.attachMode === "drift"
                    Layout.fillWidth: true
                    radius: 7
                    color: Theme.orangeSoft
                    border.color: Theme.orangeBorder
                    implicitHeight: driftCol.implicitHeight + 20

                    ColumnLayout {
                        id: driftCol
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 8

                        Text {
                            text: "⚠️ 检测到外部配置漂移（Drift）"
                            color: "#fed7aa"
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }
                        Text {
                            text: (item.configPath || "") + " 的 SHA-256 与托管记录不符（可能被手动编辑过）。LexWeir 绝不静默覆盖你的改动："
                            color: "#fed7aa"
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 6

                            Button {
                                text: "查看 Diff"
                                onClicked: studio.requestAgentDriftDiff(item.id)
                                contentItem: Text {
                                    text: parent.text; color: Theme.textPrimary; font.pixelSize: 11
                                    horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 5; implicitWidth: 72; implicitHeight: 26
                                    color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                                    border.color: Theme.borderStrong
                                }
                            }
                            Button {
                                text: "覆盖为托管配置"
                                onClicked: studio.applyAgentHosting(item.id, true)
                                contentItem: Text {
                                    text: parent.text; color: "#091124"; font.pixelSize: 11; font.weight: Font.DemiBold
                                    horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 5; implicitWidth: 106; implicitHeight: 26
                                    color: parent.hovered ? "#739eff" : Theme.accent
                                }
                            }
                            Button {
                                text: "还原托管前备份"
                                onClicked: studio.restoreAgentHosting(item.id)
                                contentItem: Text {
                                    text: parent.text; color: Theme.red; font.pixelSize: 11
                                    horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 5; implicitWidth: 106; implicitHeight: 26
                                    color: Theme.redSoft; border.color: Theme.redBorder
                                }
                            }
                        }
                    }
                }

                // Mode 1: Wrap Zero-Invasion
                RowLayout {
                    Layout.fillWidth: true
                    Text {
                        text: "模式 1：Wrap 零侵入模式（默认推荐）"
                        color: Theme.textMuted
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                        Layout.fillWidth: true
                    }
                    Rectangle {
                        radius: 5
                        color: Theme.greenSoft
                        border.color: Theme.greenBorder
                        implicitHeight: 19
                        implicitWidth: 68
                        Text {
                            anchors.centerIn: parent
                            text: "0 磁盘改写"
                            color: Theme.green
                            font.pixelSize: 10
                        }
                    }
                }

                Text {
                    text: "通过内存环境变量拉起子进程，不触碰外部 Agent 配置文件。"
                    color: Theme.textSecondary
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                }

                Rectangle {
                    Layout.fillWidth: true
                    radius: 7
                    color: Theme.bgCode
                    border.color: Theme.border
                    implicitHeight: wrapCmdTxt.implicitHeight + 18
                    Text {
                        id: wrapCmdTxt
                        anchors.fill: parent
                        anchors.margins: 9
                        text: item.wrapCmd || ""
                        color: "#d1d9e8"
                        font.family: Theme.fontMono
                        font.pixelSize: 12
                        wrapMode: Text.WrapAnywhere
                    }
                }

                RowLayout {
                    spacing: 8
                    Button {
                        text: "复制命令"
                        onClicked: studio.copyToClipboard(item.wrapCmd || "")
                        contentItem: Text {
                            text: parent.text; color: "#091124"; font.pixelSize: 12; font.weight: Font.DemiBold
                            horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6; implicitWidth: 76; implicitHeight: 28
                            color: parent.hovered ? "#739eff" : Theme.accent
                        }
                    }
                    Button {
                        enabled: !agentDrawer.isBlocked && item.id !== "default"
                        text: "在默认终端启动"
                        onClicked: studio.launchWrapInDefaultTerminal(item.id)
                        contentItem: Text {
                            text: parent.text
                            color: parent.enabled ? Theme.textPrimary : Theme.textMuted
                            font.pixelSize: 12
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6; implicitWidth: 112; implicitHeight: 28
                            color: parent.enabled && parent.hovered ? Theme.bgHover : Theme.bgSurface2
                            border.color: Theme.borderStrong
                            opacity: parent.enabled ? 1.0 : 0.55
                        }
                    }
                }

                Text {
                    text: "将注入的内存环境变量预览"
                    color: Theme.textSecondary
                    font.pixelSize: 12
                }
                Rectangle {
                    Layout.fillWidth: true
                    radius: 7
                    color: Theme.bgCode
                    border.color: Theme.border
                    implicitHeight: envPreviewTxt.implicitHeight + 18
                    Text {
                        id: envPreviewTxt
                        anchors.fill: parent
                        anchors.margins: 9
                        text: item.envPreview || ""
                        color: Theme.textSecondary
                        font.family: Theme.fontMono
                        font.pixelSize: 11
                        wrapMode: Text.WrapAnywhere
                    }
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: Theme.border }

                // Mode 2: Opt-In Reversible Hosting
                Text {
                    text: "模式 2：可逆托管模式 (Opt-In)"
                    color: Theme.textMuted
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }
                Text {
                    text: "目标文件：" + (item.configPath || "") + "\n写入前将原文件与 SHA-256 完整备份至 RocksDB cf_config，随时可一键无痕还原。"
                    color: Theme.textSecondary
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                }

                Rectangle {
                    visible: item.attachMode === "managed"
                    Layout.fillWidth: true
                    radius: 7
                    color: Theme.indigoSoft
                    border.color: Theme.indigoBorder
                    implicitHeight: managedInfoTxt.implicitHeight + 18
                    Text {
                        id: managedInfoTxt
                        anchors.fill: parent
                        anchors.margins: 9
                        text: "✓ 当前已处于托管状态 · 原始备份 SHA-256: " + (item.backupSha || "")
                        color: "#dbe2ff"
                        font.family: Theme.fontMono
                        font.pixelSize: 11
                        wrapMode: Text.WrapAnywhere
                    }
                }

                Button {
                    visible: item.attachMode === "managed"
                    Layout.fillWidth: true
                    text: "↩ 一键无痕还原原始配置"
                    onClicked: studio.restoreAgentHosting(item.id)
                    contentItem: Text {
                        text: parent.text; color: Theme.red; font.pixelSize: 12; font.weight: Font.Medium
                        horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6; implicitHeight: 32
                        color: Theme.redSoft; border.color: Theme.redBorder
                    }
                }

                Button {
                    visible: item.attachMode !== "managed"
                    enabled: !agentDrawer.isBlocked && item.id !== "default"
                    Layout.fillWidth: true
                    text: "预览 Diff 并备份托管…"
                    onClicked: studio.requestAgentHostingPreview(item.id)
                    contentItem: Text {
                        text: parent.text
                        color: parent.enabled ? Theme.textPrimary : Theme.textMuted
                        font.pixelSize: 12
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6; implicitHeight: 32
                        color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                        border.color: Theme.borderStrong
                    }
                }

                Item { Layout.preferredHeight: 18 }
            }
        }
    }
}
