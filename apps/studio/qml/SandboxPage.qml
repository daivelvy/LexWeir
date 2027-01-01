import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: sandboxPage

    readonly property var tierOptions: [
        { id: "local_private", label: "Tier 0 · 本地私有 (允许机密)" },
        { id: "enterprise_zdr", label: "Tier 1 · 企业 ZDR (允许机密)" },
        { id: "personal_paid", label: "Tier 2 · 个人付费 (默认阻断机密)" },
        { id: "web_session_sidecar", label: "Tier 3 · Web Sidecar (严格阻断)" }
    ]

    readonly property var hostableAgents: ["claude", "zcode", "codex", "gemini"]

    ScrollView {
        id: sandboxScroll
        anchors.fill: parent
        contentWidth: availableWidth
        clip: true

        ColumnLayout {
            width: Math.max(360, sandboxScroll.availableWidth - 36)
            x: 18
            y: 16
            spacing: 12

            // Page Header
            Flow {
                Layout.fillWidth: true
                spacing: 10

                ColumnLayout {
                    width: Math.min(parent.width, sandboxPage.width >= 680 ? parent.width - 230 : parent.width)
                    spacing: 2

                    Text {
                        text: "🧪 策略演练沙盒、红蓝自检与团队配置包"
                        color: Theme.textPrimary
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                    Text {
                        text: "60 秒验证本机安全护栏 · 纯内存合成数据脱敏演练 · Zero-Secret-In-Pack 团队基线分发"
                        color: Theme.textSecondary
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                        Layout.fillWidth: true
                    }
                }

                Button {
                    text: (studio && studio.xrayDrawerVisible)
                          ? "✕ 关闭生产 X-Ray 抽屉"
                          : "🔬 生产流量 X-Ray (零明文)"
                    onClicked: {
                        if (studio.xrayDrawerVisible) {
                            studio.closeProductionXRayDrawer()
                        } else {
                            studio.openProductionXRayDrawer()
                        }
                    }
                    contentItem: Text {
                        text: parent.text
                        color: (studio && studio.xrayDrawerVisible) ? Theme.accentText : Theme.textPrimary
                        font.pixelSize: 12
                        font.weight: Font.Medium
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        implicitWidth: 192
                        implicitHeight: 30
                        color: (studio && studio.xrayDrawerVisible)
                               ? Theme.accentSoft
                               : (parent.hovered ? Theme.bgHover : Theme.bgSurface2)
                        border.color: (studio && studio.xrayDrawerVisible)
                                      ? Theme.accent
                                      : Theme.borderStrong
                    }
                }
            }

            // Sub-tab Navigation Bar (drill | xray | pack)
            Rectangle {
                Layout.fillWidth: true
                radius: 8
                color: Theme.bgInput
                border.color: Theme.border
                implicitHeight: 38

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 4
                    spacing: 4

                    Repeater {
                        model: [
                            { id: "drill", label: "🛡️ 60 秒红蓝对抗自检" },
                            { id: "xray", label: "🔬 X-Ray 明文脱敏演练" },
                            { id: "pack", label: "📦 团队配置包 (.lexweir-pack)" }
                        ]

                        delegate: Button {
                            required property var modelData
                            readonly property bool active: studio && studio.sandboxTab === modelData.id
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            text: modelData.label
                            onClicked: studio.setSandboxTab(modelData.id)
                            contentItem: Text {
                                text: parent.text
                                color: active ? Theme.accentText : Theme.textSecondary
                                font.pixelSize: 12
                                font.weight: active ? Font.DemiBold : Font.Medium
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                            }
                            background: Rectangle {
                                radius: 6
                                color: active ? Theme.accentSoft : (parent.hovered ? Theme.bgSurface : "transparent")
                                border.color: active ? Theme.accent : "transparent"
                            }
                        }
                    }
                }
            }

            // =================================================================
            // SUB-TAB 1: 60-Second Red/Blue Adversarial Self-Test ("drill")
            // =================================================================
            ColumnLayout {
                visible: !studio || studio.sandboxTab === "drill"
                Layout.fillWidth: true
                spacing: 12

                // Top Action Header
                Rectangle {
                    Layout.fillWidth: true
                    radius: 10
                    color: Theme.bgSurface
                    border.color: Theme.border
                    implicitHeight: drillHeaderFlow.implicitHeight + 24

                    Flow {
                        id: drillHeaderFlow
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 10

                        ColumnLayout {
                            width: Math.min(parent.width, sandboxPage.width >= 760 ? parent.width - 270 : parent.width)
                            spacing: 3
                            Text {
                                text: "60 秒「红蓝对抗」3 关交互式安全体检"
                                color: Theme.textPrimary
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                            }
                            Text {
                                text: "所有探测均携带 LEXWEIR_SYNTHETIC_CANARY_DO_NOT_USE 与 synthetic_self_test: true 标识（0 外部 Token 消耗 · 绝不污染生产统计 · 绝不假绿）。"
                                color: Theme.textSecondary
                                font.pixelSize: 11
                                wrapMode: Text.WordWrap
                                Layout.fillWidth: true
                            }
                        }

                        RowLayout {
                            spacing: 8
                            Button {
                                text: (studio && studio.selfTestRunning) ? "⏳ 体检运行中..." : "▶ 一键运行全部 3 关"
                                enabled: studio && !studio.selfTestRunning
                                onClicked: studio.runSelfTestStage("all")
                                contentItem: Text {
                                    text: parent.text
                                    color: "#091124"
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 6
                                    implicitWidth: 148
                                    implicitHeight: 30
                                    color: parent.hovered ? "#739eff" : Theme.accent
                                    opacity: parent.enabled ? 1.0 : 0.6
                                }
                            }

                            Button {
                                text: "重置"
                                enabled: studio && !studio.selfTestRunning
                                onClicked: studio.resetSelfTest()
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
                                    implicitHeight: 30
                                    color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                                    border.color: Theme.borderStrong
                                }
                            }
                        }
                    }
                }

                // Audit-Only Warning Callout (NEVER false-green)
                Rectangle {
                    visible: studio && studio.auditOnly
                    Layout.fillWidth: true
                    radius: 8
                    color: Theme.amberSoft
                    border.color: Theme.amberBorder
                    implicitHeight: auditWarnRow.implicitHeight + 16

                    RowLayout {
                        id: auditWarnRow
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 8
                        Text { text: "⚠️"; font.pixelSize: 14 }
                        Text {
                            text: "当前策略开启了 audit_only=true 试运行模式：第 1 关将如实标黄告警并拒绝产出「全绿安检回执」，请在正式防泄密前关闭试运行模式！"
                            color: Theme.amber
                            font.pixelSize: 12
                            font.weight: Font.Medium
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }
                }

                // Kill Switch / Disconnected Blocked Callout
                Rectangle {
                    visible: studio && (studio.killSwitchActive || !studio.connected || studio.selfTestBlockedReason.length > 0)
                    Layout.fillWidth: true
                    radius: 8
                    color: Theme.redSoft
                    border.color: Theme.redBorder
                    implicitHeight: blockWarnRow.implicitHeight + 16

                    RowLayout {
                        id: blockWarnRow
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 10
                        Text { text: "⏻"; color: Theme.red; font.pixelSize: 14 }
                        Text {
                            text: {
                                if (studio && studio.selfTestBlockedReason.length > 0)
                                    return studio.selfTestBlockedReason
                                if (studio && studio.killSwitchActive)
                                    return "Kill Switch 已激活：请先恢复网关流量再执行红蓝自检（严禁断流态误报通过）。"
                                return "ControlPlane 处于 Disconnected 状态，请先恢复连接再执行红蓝自检。"
                            }
                            color: Theme.redTextLight
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                        Button {
                            visible: studio && studio.killSwitchActive
                            text: "恢复网关"
                            onClicked: studio.toggleKillSwitch()
                            contentItem: Text {
                                text: parent.text
                                color: "#091124"
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 6
                                implicitWidth: 74
                                implicitHeight: 26
                                color: parent.hovered ? "#739eff" : Theme.accent
                            }
                        }
                    }
                }

                // 3-Stage Cards Grid
                GridLayout {
                    Layout.fillWidth: true
                    columns: sandboxPage.width >= 780 ? 3 : 1
                    columnSpacing: 12
                    rowSpacing: 12

                    Repeater {
                        model: studio ? studio.selfTestStages : []

                        delegate: Rectangle {
                            id: stageCard
                            required property var modelData
                            readonly property string st: modelData.status || "idle"

                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignTop
                            radius: 10
                            color: Theme.bgSurface
                            border.color: {
                                if (st === "pass") return Theme.greenBorder
                                if (st === "warn") return Theme.amberBorder
                                if (st === "fail" || st === "blocked") return Theme.redBorder
                                if (st === "running") return Theme.accent
                                return Theme.border
                            }
                            border.width: (st === "pass" || st === "warn" || st === "fail") ? 2 : 1
                            implicitHeight: stageCol.implicitHeight + 24

                            ColumnLayout {
                                id: stageCol
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: 12
                                spacing: 8

                                RowLayout {
                                    Layout.fillWidth: true
                                    Text {
                                        text: {
                                            if (st === "pass") return "🛡️"
                                            if (st === "warn") return "⚠️"
                                            if (st === "fail") return "❌"
                                            if (st === "blocked") return "⏻"
                                            if (st === "running") return "⏳"
                                            return modelData.id === "s1" ? "1️⃣" : (modelData.id === "s2" ? "2️⃣" : "3️⃣")
                                        }
                                        font.pixelSize: 18
                                    }
                                    Item { Layout.fillWidth: true }
                                    Rectangle {
                                        radius: 6
                                        color: {
                                            if (st === "pass") return Theme.greenSoft
                                            if (st === "warn") return Theme.amberSoft
                                            if (st === "fail" || st === "blocked") return Theme.redSoft
                                            if (st === "running") return Theme.accentSoft
                                            return Theme.bgSurface2
                                        }
                                        border.color: {
                                            if (st === "pass") return Theme.greenBorder
                                            if (st === "warn") return Theme.amberBorder
                                            if (st === "fail" || st === "blocked") return Theme.redBorder
                                            if (st === "running") return Theme.accent
                                            return Theme.border
                                        }
                                        implicitWidth: stageBadgeTxt.implicitWidth + 12
                                        implicitHeight: 22
                                        Text {
                                            id: stageBadgeTxt
                                            anchors.centerIn: parent
                                            text: modelData.badge || "待运行"
                                            color: {
                                                if (st === "pass") return Theme.green
                                                if (st === "warn") return Theme.amber
                                                if (st === "fail" || st === "blocked") return Theme.red
                                                if (st === "running") return Theme.accentText
                                                return Theme.textMuted
                                            }
                                            font.pixelSize: 10
                                            font.weight: Font.DemiBold
                                        }
                                    }
                                }

                                Text {
                                    text: modelData.title || ""
                                    color: Theme.textPrimary
                                    font.pixelSize: 13
                                    font.weight: Font.DemiBold
                                    wrapMode: Text.WordWrap
                                    Layout.fillWidth: true
                                }

                                Text {
                                    text: modelData.description || ""
                                    color: Theme.textSecondary
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                    Layout.fillWidth: true
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    radius: 6
                                    color: Theme.bgInput
                                    border.color: Theme.border
                                    implicitHeight: stageDetailTxt.implicitHeight + 14

                                    Text {
                                        id: stageDetailTxt
                                        anchors.fill: parent
                                        anchors.margins: 7
                                        text: modelData.detail || ""
                                        color: {
                                            if (st === "pass") return Theme.green
                                            if (st === "warn") return Theme.amber
                                            if (st === "fail" || st === "blocked") return Theme.redTextLight
                                            return Theme.textMuted
                                        }
                                        font.pixelSize: 11
                                        wrapMode: Text.WordWrap
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    Text {
                                        text: "synthetic_self_test: true"
                                        color: Theme.textMuted
                                        font.family: Theme.fontMono
                                        font.pixelSize: 10
                                        Layout.fillWidth: true
                                        elide: Text.ElideRight
                                    }
                                    Button {
                                        text: "单独运行"
                                        enabled: studio && !studio.selfTestRunning
                                        onClicked: studio.runSelfTestStage(modelData.id)
                                        contentItem: Text {
                                            text: parent.text
                                            color: Theme.textPrimary
                                            font.pixelSize: 11
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                        background: Rectangle {
                                            radius: 5
                                            implicitWidth: 68
                                            implicitHeight: 24
                                            color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                                            border.color: Theme.borderStrong
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // Pass Receipt Card (ONLY visible when all 3 stages pass AND audit_only == false)
                Rectangle {
                    visible: studio && studio.selfTestAllPassed && studio.selfTestReceipt.length > 0
                    Layout.fillWidth: true
                    radius: 10
                    color: "#122620"
                    border.color: Theme.greenBorder
                    implicitHeight: receiptCol.implicitHeight + 24

                    ColumnLayout {
                        id: receiptCol
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 8

                        RowLayout {
                            Layout.fillWidth: true
                            Text {
                                text: "🎉 本机安检通过回执（3/3 护栏全绿 · 可复制到团队群报备）"
                                color: Theme.green
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                            }
                            Button {
                                text: "📋 一键复制回执"
                                onClicked: studio.copySelfTestReceipt()
                                contentItem: Text {
                                    text: parent.text
                                    color: "#091124"
                                    font.pixelSize: 11
                                    font.weight: Font.DemiBold
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 6
                                    implicitWidth: 116
                                    implicitHeight: 28
                                    color: parent.hovered ? "#5eead4" : Theme.green
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            radius: 6
                            color: Theme.bgCode
                            border.color: Theme.greenBorder
                            implicitHeight: receiptBodyTxt.implicitHeight + 16

                            Text {
                                id: receiptBodyTxt
                                anchors.fill: parent
                                anchors.margins: 8
                                text: studio ? studio.selfTestReceipt : ""
                                color: Theme.textPrimary
                                font.family: Theme.fontMono
                                font.pixelSize: 11
                                wrapMode: Text.WrapAnywhere
                            }
                        }
                    }
                }
            }

            // =================================================================
            // SUB-TAB 2: Policy Drill Sandbox ("xray") — In-Memory Synthetic Only
            // =================================================================
            ColumnLayout {
                visible: studio && studio.sandboxTab === "xray"
                Layout.fillWidth: true
                spacing: 10

                // In-Memory Isolation Notice
                Rectangle {
                    Layout.fillWidth: true
                    radius: 8
                    color: Theme.blueSoft
                    border.color: Theme.blueBorder
                    implicitHeight: sandboxInfoRow.implicitHeight + 16

                    RowLayout {
                        id: sandboxInfoRow
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 8
                        Text { text: "🧪"; font.pixelSize: 14 }
                        Text {
                            text: "策略演练沙盒（仅限手动选择/输入的合成假数据）：实时调用真实 L1B 信任围栏与 should_strip_downstream_auth_header 规则预览脱敏效果；绝不落盘 cf_traffic_redacted，切换页面或退出即物理清零内存。"
                            color: Theme.textPrimary
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }
                }

                // Preset Selector & Target Trust-Tier Toolbar
                Flow {
                    Layout.fillWidth: true
                    spacing: 8

                    Repeater {
                        model: studio ? studio.sandboxPresets : []
                        delegate: Button {
                            required property var modelData
                            readonly property bool isCurrent: studio && studio.sandboxPresetKey === modelData.key
                            text: modelData.label
                            onClicked: studio.selectSandboxPreset(modelData.key)
                            contentItem: Text {
                                text: parent.text
                                color: isCurrent ? "#091124" : Theme.textPrimary
                                font.pixelSize: 11
                                font.weight: isCurrent ? Font.DemiBold : Font.Medium
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 6
                                implicitWidth: contentItem.implicitWidth + 18
                                implicitHeight: 28
                                color: isCurrent ? Theme.accent : (parent.hovered ? Theme.bgHover : Theme.bgSurface2)
                                border.color: isCurrent ? Theme.accent : Theme.borderStrong
                            }
                        }
                    }

                    Button {
                        text: "🧹 清空内存"
                        onClicked: studio.clearSandboxMemory()
                        contentItem: Text {
                            text: parent.text
                            color: Theme.textSecondary
                            font.pixelSize: 11
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6
                            implicitWidth: 88
                            implicitHeight: 28
                            color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                            border.color: Theme.border
                        }
                    }

                    RowLayout {
                        spacing: 6
                        Text {
                            text: "目标 Trust-Tier:"
                            color: Theme.textSecondary
                            font.pixelSize: 11
                        }
                        Repeater {
                            model: sandboxPage.tierOptions
                            delegate: Button {
                                required property var modelData
                                readonly property bool selected: studio && studio.sandboxTargetTier === modelData.id
                                text: modelData.id === "local_private" ? "T0"
                                      : (modelData.id === "enterprise_zdr" ? "T1"
                                         : (modelData.id === "personal_paid" ? "T2" : "T3"))
                                onClicked: studio.setSandboxTargetTier(modelData.id)
                                contentItem: Text {
                                    text: parent.text
                                    color: selected ? Theme.tierFg(modelData.id) : Theme.textSecondary
                                    font.pixelSize: 11
                                    font.weight: selected ? Font.Bold : Font.Medium
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 6
                                    implicitWidth: 36
                                    implicitHeight: 28
                                    color: selected ? Theme.tierBg(modelData.id) : Theme.bgSurface2
                                    border.color: selected ? Theme.tierBorder(modelData.id) : Theme.border
                                }
                            }
                        }
                    }
                }

                // 3-Column Live Sandbox Workbench
                GridLayout {
                    Layout.fillWidth: true
                    columns: sandboxPage.width >= 820 ? 3 : 1
                    columnSpacing: 10
                    rowSpacing: 10

                    // Column 1: Synthetic Input Editors (In-Memory Only)
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignTop
                        radius: 8
                        color: Theme.bgSurface
                        border.color: Theme.border
                        implicitHeight: inputCol.implicitHeight + 20

                        ColumnLayout {
                            id: inputCol
                            anchors.fill: parent
                            anchors.margins: 10
                            spacing: 6

                            RowLayout {
                                Layout.fillWidth: true
                                Text {
                                    text: "📥 合成入站原文 (仅内存)"
                                    color: Theme.textPrimary
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    Layout.fillWidth: true
                                }
                                Text {
                                    text: "不落盘"
                                    color: Theme.textMuted
                                    font.pixelSize: 10
                                }
                            }

                            Text {
                                text: "HTTP Headers"
                                color: Theme.textMuted
                                font.pixelSize: 10
                            }

                            TextArea {
                                id: sandboxHeadersInput
                                Layout.fillWidth: true
                                Layout.preferredHeight: 82
                                text: studio ? studio.sandboxHeaders : ""
                                placeholderText: "点击上方 3 套安全假样本，或手动输入合成 Header（如 x-api-key: LEXWEIR_SYNTHETIC_...）"
                                placeholderTextColor: Theme.textMuted
                                color: Theme.textPrimary
                                font.family: Theme.fontMono
                                font.pixelSize: 11
                                wrapMode: TextEdit.WrapAnywhere
                                background: Rectangle {
                                    radius: 6
                                    color: Theme.bgInput
                                    border.color: sandboxHeadersInput.activeFocus ? Theme.accent : Theme.border
                                }
                                onTextChanged: {
                                    if (studio && text !== studio.sandboxHeaders) {
                                        studio.setSandboxHeaders(text)
                                    }
                                }
                            }

                            Text {
                                text: "Prompt / 代码片段（请勿粘贴生产真实密钥）"
                                color: Theme.textMuted
                                font.pixelSize: 10
                            }

                            TextArea {
                                id: sandboxBodyInput
                                Layout.fillWidth: true
                                Layout.preferredHeight: 156
                                text: studio ? studio.sandboxBody : ""
                                placeholderText: "在此选择预设或输入包含 // @confidential、.env.prod、假 RSA 私钥或合成高熵密钥的文本..."
                                placeholderTextColor: Theme.textMuted
                                color: Theme.textPrimary
                                font.family: Theme.fontMono
                                font.pixelSize: 11
                                wrapMode: TextEdit.WrapAnywhere
                                background: Rectangle {
                                    radius: 6
                                    color: Theme.bgInput
                                    border.color: sandboxBodyInput.activeFocus ? Theme.accent : Theme.border
                                }
                                onTextChanged: {
                                    if (studio && text !== studio.sandboxBody) {
                                        studio.setSandboxBody(text)
                                    }
                                }
                            }
                        }
                    }

                    // Column 2: LexWeir L1A/L1B Shield Evaluation
                    Rectangle {
                        readonly property var sim: studio ? studio.sandboxResult : ({})
                        Layout.fillWidth: sandboxPage.width < 820
                        Layout.preferredWidth: sandboxPage.width >= 820 ? 228 : -1
                        Layout.alignment: Qt.AlignTop
                        radius: 8
                        color: "#131724"
                        border.color: (sim && sim.blocked) ? Theme.redBorder : Theme.border
                        implicitHeight: shieldCol.implicitHeight + 20

                        ColumnLayout {
                            id: shieldCol
                            anchors.fill: parent
                            anchors.margins: 10
                            spacing: 8

                            Text {
                                text: "⚡ LexWeir L1A / L1B 护盾判定"
                                color: Theme.accentText
                                font.pixelSize: 12
                                font.weight: Font.Bold
                                Layout.alignment: Qt.AlignHCenter
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                radius: 6
                                color: Theme.bgInput
                                border.color: Theme.border
                                implicitHeight: hdrStripCol.implicitHeight + 12

                                ColumnLayout {
                                    id: hdrStripCol
                                    anchors.fill: parent
                                    anchors.margins: 6
                                    spacing: 3
                                    Text {
                                        text: "Header 剥离 (L1B)"
                                        color: Theme.textMuted
                                        font.pixelSize: 10
                                        Layout.fillWidth: true
                                        wrapMode: Text.WordWrap
                                    }
                                    Text {
                                        text: {
                                            if (!studio || !studio.sandboxResult.hasInput) return "待输入合成样本"
                                            var arr = studio.sandboxResult.strippedHeaders || []
                                            return arr.length > 0 ? arr.join(", ") : "无敏感下游 Header"
                                        }
                                        color: (studio && studio.sandboxResult.strippedHeaders && studio.sandboxResult.strippedHeaders.length > 0)
                                               ? Theme.red
                                               : Theme.textSecondary
                                        font.family: Theme.fontMono
                                        font.pixelSize: 11
                                        wrapMode: Text.WrapAnywhere
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                radius: 6
                                color: Theme.bgInput
                                border.color: Theme.border
                                implicitHeight: vaultPreviewCol.implicitHeight + 12

                                ColumnLayout {
                                    id: vaultPreviewCol
                                    anchors.fill: parent
                                    anchors.margins: 6
                                    spacing: 3
                                    Text {
                                        text: "合成凭证脱敏演练 (线性扫描 + 香农熵)"
                                        color: Theme.textMuted
                                        font.pixelSize: 10
                                        Layout.fillWidth: true
                                        wrapMode: Text.WordWrap
                                    }
                                    Text {
                                        text: (studio && studio.sandboxResult.hasInput)
                                              ? ("捕获替换 " + (studio.sandboxResult.vaultMatchCount || 0) + " 处高熵/前缀凭证")
                                              : "待运行"
                                        color: Theme.green
                                        font.family: Theme.fontMono
                                        font.pixelSize: 11
                                        Layout.fillWidth: true
                                        wrapMode: Text.WordWrap
                                    }
                                    Repeater {
                                        model: (studio && studio.sandboxResult.vaultMatches) ? studio.sandboxResult.vaultMatches : []
                                        delegate: Text {
                                            required property var modelData
                                            text: modelData.slot + " · " + modelData.kind + " (H=" + modelData.entropy + ")"
                                            color: Theme.textSecondary
                                            font.family: Theme.fontMono
                                            font.pixelSize: 10
                                            wrapMode: Text.WrapAnywhere
                                            Layout.fillWidth: true
                                        }
                                    }
                                }
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                radius: 6
                                color: Theme.bgInput
                                border.color: {
                                    if (!studio || !studio.sandboxResult.hasInput) return Theme.border
                                    if (studio.sandboxResult.verdictKind === "block") return Theme.redBorder
                                    if (studio.sandboxResult.verdictKind === "warn") return Theme.amberBorder
                                    return Theme.greenBorder
                                }
                                implicitHeight: fenceBoxCol.implicitHeight + 12

                                ColumnLayout {
                                    id: fenceBoxCol
                                    anchors.fill: parent
                                    anchors.margins: 6
                                    spacing: 3
                                    Text {
                                        text: "机密围栏判定 (" + (studio ? studio.sandboxTargetTier : "") + ")"
                                        color: Theme.textMuted
                                        font.pixelSize: 10
                                    }
                                    Text {
                                        text: (studio && studio.sandboxResult.hasInput)
                                              ? (studio.sandboxResult.verdictLabel || "")
                                              : "等待选择合成假样本"
                                        color: {
                                            if (!studio || !studio.sandboxResult.hasInput) return Theme.textMuted
                                            if (studio.sandboxResult.verdictKind === "block") return Theme.red
                                            if (studio.sandboxResult.verdictKind === "warn") return Theme.amber
                                            return Theme.green
                                        }
                                        font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                        wrapMode: Text.WordWrap
                                        Layout.fillWidth: true
                                    }
                                    Text {
                                        visible: Boolean(studio && studio.sandboxResult.hasInput && studio.sandboxResult.isConfidential)
                                        text: "命中规则：" + (studio && studio.sandboxResult.confidentialRuleLabel ? studio.sandboxResult.confidentialRuleLabel : "")
                                        color: Theme.textSecondary
                                        font.pixelSize: 10
                                        wrapMode: Text.WordWrap
                                        Layout.fillWidth: true
                                    }
                                }
                            }
                        }
                    }

                    // Column 3: Egress Preview OR 0 Bytes Sent to Upstream Shield
                    Rectangle {
                        id: egressPane
                        readonly property var sim: studio ? studio.sandboxResult : ({})
                        readonly property bool simHasInput: Boolean(sim && sim.hasInput)
                        readonly property bool simBlocked: Boolean(simHasInput && sim.blocked)

                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignTop
                        radius: 8
                        color: simBlocked ? "#240d13" : Theme.bgCode
                        border.color: simBlocked ? Theme.redBorder : Theme.border
                        implicitHeight: Math.max(280, egressCol.implicitHeight + 20)
                        clip: true

                        Canvas {
                            visible: egressPane.simBlocked
                            anchors.fill: parent
                            onPaint: {
                                var ctx = getContext("2d")
                                ctx.clearRect(0, 0, width, height)
                                ctx.fillStyle = "#260d12"
                                ctx.fillRect(0, 0, width, height)
                                ctx.strokeStyle = "rgba(248, 113, 113, 0.16)"
                                ctx.lineWidth = 8
                                for (var x = -height; x < width + height; x += 22) {
                                    ctx.beginPath()
                                    ctx.moveTo(x, height)
                                    ctx.lineTo(x + height, 0)
                                    ctx.stroke()
                                }
                            }
                            onWidthChanged: requestPaint()
                            onHeightChanged: requestPaint()
                        }

                        ColumnLayout {
                            id: egressCol
                            anchors.fill: parent
                            anchors.margins: 10
                            spacing: 8

                            RowLayout {
                                Layout.fillWidth: true
                                Text {
                                    text: "📤 模拟出站实载 (Egress)"
                                    color: egressPane.simBlocked ? Theme.redTextLight : Theme.textPrimary
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    Layout.fillWidth: true
                                }
                                Text {
                                    text: egressPane.simBlocked
                                          ? "BLOCKED"
                                          : (studio && studio.sandboxResult.targetTierCode ? studio.sandboxResult.targetTierCode : "")
                                    color: egressPane.simBlocked ? Theme.red : Theme.green
                                    font.family: Theme.fontMono
                                    font.pixelSize: 11
                                    font.weight: Font.Bold
                                }
                            }

                            // Empty State
                            Text {
                                visible: !egressPane.simHasInput
                                Layout.fillWidth: true
                                Layout.topMargin: 42
                                text: "尚未输入或选择合成假样本。\n请点击上方 3 套内置安全假样本，或在左侧输入合成测试内容即时预览。"
                                color: Theme.textMuted
                                font.pixelSize: 12
                                wrapMode: Text.WordWrap
                                horizontalAlignment: Text.AlignHCenter
                            }

                            // Blocked Shield State
                            ColumnLayout {
                                visible: egressPane.simBlocked
                                Layout.fillWidth: true
                                Layout.topMargin: 28
                                spacing: 6

                                Text {
                                    text: "🛡️"
                                    font.pixelSize: 28
                                    Layout.alignment: Qt.AlignHCenter
                                }
                                Text {
                                    text: "0 Bytes Sent to Upstream"
                                    color: Theme.redTextLight
                                    font.pixelSize: 14
                                    font.weight: Font.Bold
                                    Layout.alignment: Qt.AlignHCenter
                                }
                                Text {
                                    text: "HTTP " + (studio ? studio.sandboxResult.rejectHttpStatus : 400) + " · " + (studio ? studio.sandboxResult.rejectCode : "fail_closed")
                                    color: Theme.red
                                    font.family: Theme.fontMono
                                    font.pixelSize: 10
                                    wrapMode: Text.WrapAnywhere
                                    horizontalAlignment: Text.AlignHCenter
                                    Layout.fillWidth: true
                                }
                                Text {
                                    text: "检测到机密围栏特征且目标层级低于 enterprise_zdr，已按 fail_closed 物理拦截。切换至 T0/T1 可预览高信任域放行态。"
                                    color: "#fca5a5"
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                    horizontalAlignment: Text.AlignHCenter
                                    Layout.fillWidth: true
                                }
                            }

                            // Allowed Egress Preview State
                            ColumnLayout {
                                visible: egressPane.simHasInput && !egressPane.simBlocked
                                Layout.fillWidth: true
                                spacing: 6

                                Text {
                                    Layout.fillWidth: true
                                    text: studio ? (studio.sandboxResult.egressHeaderPreview || "") : ""
                                    color: Theme.green
                                    font.family: Theme.fontMono
                                    font.pixelSize: 10
                                    wrapMode: Text.WrapAnywhere
                                }
                                Rectangle {
                                    Layout.fillWidth: true
                                    height: 1
                                    color: Theme.border
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: studio ? (studio.sandboxResult.egressBodyPreview || "") : ""
                                    color: "#cbd5e1"
                                    font.family: Theme.fontMono
                                    font.pixelSize: 10
                                    wrapMode: Text.WrapAnywhere
                                }
                            }
                        }
                    }
                }
            }

            // =================================================================
            // SUB-TAB 3: Team Configuration Pack (.lexweir-pack) ("pack")
            // =================================================================
            GridLayout {
                visible: studio && studio.sandboxTab === "pack"
                Layout.fillWidth: true
                columns: sandboxPage.width >= 840 ? 2 : 1
                columnSpacing: 12
                rowSpacing: 12

                // LEFT CARD: Tech Lead Zero-Secret Exporter
                Rectangle {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    radius: 10
                    color: Theme.bgSurface
                    border.color: Theme.border
                    implicitHeight: exportCol.implicitHeight + 24

                    ColumnLayout {
                        id: exportCol
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 10

                        RowLayout {
                            Layout.fillWidth: true
                            Text {
                                text: "📤 导出团队配置包 (.lexweir-pack)"
                                color: Theme.textPrimary
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                                Layout.fillWidth: true
                            }
                            Rectangle {
                                radius: 6
                                color: Theme.greenSoft
                                border.color: Theme.greenBorder
                                implicitWidth: zeroCredTxt.implicitWidth + 12
                                implicitHeight: 22
                                Text {
                                    id: zeroCredTxt
                                    anchors.centerIn: parent
                                    text: "0 项明文凭证"
                                    color: Theme.green
                                    font.pixelSize: 10
                                    font.weight: Font.DemiBold
                                }
                            }
                        }

                        Text {
                            text: "强制执行 Zero-Secret-In-Pack：自动剥离全部 api_key / cookie / upstream_bearer_token，生成 SHA-256 校验和与推荐托管 Agent 列表。"
                            color: Theme.textSecondary
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            Text { text: "团队基线说明"; color: Theme.textSecondary; font.pixelSize: 11 }
                            TextField {
                                Layout.fillWidth: true
                                text: studio ? studio.packNote : ""
                                color: Theme.textPrimary
                                font.pixelSize: 12
                                background: Rectangle {
                                    radius: 6
                                    color: Theme.bgInput
                                    border.color: parent.activeFocus ? Theme.accent : Theme.border
                                    implicitHeight: 32
                                }
                                onTextEdited: studio.setPackNote(text)
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            Text { text: "推荐新成员启用的可逆托管 Agent"; color: Theme.textSecondary; font.pixelSize: 11 }
                            Flow {
                                Layout.fillWidth: true
                                spacing: 8
                                Repeater {
                                    model: sandboxPage.hostableAgents
                                    delegate: CheckBox {
                                        id: recAgentCheck
                                        required property string modelData
                                        checked: studio && studio.packRecommendedAgents.indexOf(modelData) >= 0
                                        text: modelData
                                        onToggled: studio.togglePackRecommendedAgent(modelData, checked)
                                        indicator: Rectangle {
                                            implicitWidth: 16
                                            implicitHeight: 16
                                            x: recAgentCheck.leftPadding
                                            y: parent.height / 2 - height / 2
                                            radius: 4
                                            color: recAgentCheck.checked ? Theme.accentSoft : Theme.bgInput
                                            border.color: recAgentCheck.checked ? Theme.accent : Theme.borderStrong
                                            Text {
                                                anchors.centerIn: parent
                                                visible: recAgentCheck.checked
                                                text: "✓"
                                                color: Theme.accentText
                                                font.pixelSize: 11
                                                font.weight: Font.Bold
                                            }
                                        }
                                        contentItem: Text {
                                            text: parent.text
                                            color: Theme.textPrimary
                                            font.family: Theme.fontMono
                                            font.pixelSize: 11
                                            leftPadding: parent.indicator.width + 6
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                    }
                                }
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            Text { text: "本地导出路径"; color: Theme.textSecondary; font.pixelSize: 11 }
                            TextField {
                                Layout.fillWidth: true
                                text: studio ? studio.packExportPath : ""
                                color: Theme.textPrimary
                                font.family: Theme.fontMono
                                font.pixelSize: 11
                                background: Rectangle {
                                    radius: 6
                                    color: Theme.bgInput
                                    border.color: parent.activeFocus ? Theme.accent : Theme.border
                                    implicitHeight: 32
                                }
                                onTextEdited: studio.setPackExportPath(text)
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            radius: 6
                            color: Theme.bgCode
                            border.color: Theme.border
                            implicitHeight: 168

                            Flickable {
                                anchors.fill: parent
                                anchors.margins: 8
                                contentWidth: width
                                contentHeight: exportJsonTxt.implicitHeight
                                clip: true
                                Text {
                                    id: exportJsonTxt
                                    width: parent.width
                                    text: studio ? studio.packExportPreviewJson : ""
                                    color: "#cbd5e1"
                                    font.family: Theme.fontMono
                                    font.pixelSize: 10
                                    wrapMode: Text.WrapAnywhere
                                }
                            }
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 8

                            Button {
                                text: "💾 导出 .lexweir-pack 文件"
                                onClicked: studio.exportTeamPackToFile("")
                                contentItem: Text {
                                    text: parent.text
                                    color: "#091124"
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 6
                                    implicitWidth: 164
                                    implicitHeight: 30
                                    color: parent.hovered ? "#739eff" : Theme.accent
                                }
                            }

                            Button {
                                text: "📋 复制包 JSON"
                                onClicked: studio.copyTeamPackJson()
                                contentItem: Text {
                                    text: parent.text
                                    color: Theme.textPrimary
                                    font.pixelSize: 12
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 6
                                    implicitWidth: 112
                                    implicitHeight: 30
                                    color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                                    border.color: Theme.borderStrong
                                }
                            }

                            Button {
                                text: "📨 复制入职说明"
                                onClicked: studio.copyTeamPackInvite()
                                contentItem: Text {
                                    text: parent.text
                                    color: Theme.textPrimary
                                    font.pixelSize: 12
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 6
                                    implicitWidth: 116
                                    implicitHeight: 30
                                    color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                                    border.color: Theme.borderStrong
                                }
                            }
                        }
                    }
                }

                // RIGHT CARD: 3-Step Safe Importer (DropArea + Path + Sample Buttons + Diff + Hosting)
                Rectangle {
                    id: importPackCard
                    readonly property var preview: studio ? studio.packImportPreview : ({})
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    radius: 10
                    color: Theme.bgSurface
                    border.color: Theme.border
                    implicitHeight: importCol.implicitHeight + 24

                    ColumnLayout {
                        id: importCol
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 10

                        RowLayout {
                            Layout.fillWidth: true
                            Text {
                                text: "📥 成员侧三步安全导入预检"
                                color: Theme.textPrimary
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                                Layout.fillWidth: true
                            }
                            Rectangle {
                                radius: 6
                                color: Theme.blueSoft
                                border.color: Theme.blueBorder
                                implicitWidth: guardBadgeTxt.implicitWidth + 12
                                implicitHeight: 22
                                Text {
                                    id: guardBadgeTxt
                                    anchors.centerIn: parent
                                    text: "Zero-Secret-In-Pack 守卫"
                                    color: Theme.blue
                                    font.pixelSize: 10
                                    font.weight: Font.DemiBold
                                }
                            }
                        }

                        // Built-in verification buttons
                        Flow {
                            Layout.fillWidth: true
                            spacing: 8
                            Button {
                                text: "✅ 示例预检：正常团队基线包"
                                onClicked: studio.previewSampleTeamPack("clean")
                                contentItem: Text {
                                    text: parent.text
                                    color: Theme.green
                                    font.pixelSize: 11
                                    font.weight: Font.DemiBold
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 6
                                    implicitWidth: 184
                                    implicitHeight: 28
                                    color: parent.hovered ? "#3034d399" : Theme.greenSoft
                                    border.color: Theme.greenBorder
                                }
                            }
                            Button {
                                text: "🚨 示例预检：含明文密钥污染包"
                                onClicked: studio.previewSampleTeamPack("poisoned")
                                contentItem: Text {
                                    text: parent.text
                                    color: Theme.red
                                    font.pixelSize: 11
                                    font.weight: Font.DemiBold
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 6
                                    implicitWidth: 196
                                    implicitHeight: 28
                                    color: parent.hovered ? "#38f87171" : Theme.redSoft
                                    border.color: Theme.redBorder
                                }
                            }
                        }

                        // Local file path input + Load button
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            TextField {
                                id: importFilePathField
                                Layout.fillWidth: true
                                placeholderText: "输入本地 .lexweir-pack 文件路径，或直接拖入下方区域..."
                                placeholderTextColor: Theme.textMuted
                                color: Theme.textPrimary
                                font.family: Theme.fontMono
                                font.pixelSize: 11
                                background: Rectangle {
                                    radius: 6
                                    color: Theme.bgInput
                                    border.color: parent.activeFocus ? Theme.accent : Theme.border
                                    implicitHeight: 30
                                }
                            }
                            Button {
                                text: "读取预检"
                                onClicked: studio.previewTeamPackFile(importFilePathField.text)
                                contentItem: Text {
                                    text: parent.text
                                    color: Theme.textPrimary
                                    font.pixelSize: 11
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 6
                                    implicitWidth: 74
                                    implicitHeight: 30
                                    color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                                    border.color: Theme.borderStrong
                                }
                            }
                        }

                        // Empty State / Drag-and-Drop Zone (DropArea — QtQuick LGPLv3 native)
                        Rectangle {
                            visible: !(importPackCard.preview && importPackCard.preview.hasPreview)
                            Layout.fillWidth: true
                            Layout.preferredHeight: 132
                            radius: 8
                            color: packDropArea.containsDrag ? Theme.accentSoft : Theme.bgInput
                            border.color: packDropArea.containsDrag ? Theme.accent : Theme.borderStrong
                            border.width: 2

                            DropArea {
                                id: packDropArea
                                anchors.fill: parent
                                onDropped: function(drop) {
                                    if (drop.hasUrls && drop.urls.length > 0) {
                                        studio.previewTeamPackFile(drop.urls[0].toString())
                                    } else if (drop.hasText && drop.text.trim().length > 0) {
                                        studio.previewTeamPackJson(drop.text, "dropped.lexweir-pack")
                                    }
                                }
                            }

                            ColumnLayout {
                                anchors.centerIn: parent
                                width: parent.width - 32
                                spacing: 5
                                Text {
                                    text: packDropArea.containsDrag
                                          ? "松开即可执行三步安全预检"
                                          : "📦 拖入 .lexweir-pack 文件到此处"
                                    color: packDropArea.containsDrag ? Theme.accentText : Theme.textPrimary
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    Layout.alignment: Qt.AlignHCenter
                                }
                                Text {
                                    text: "Step 1: SHA-256 + Zero-Secret + 回环地址守卫 → Step 2: validate_draft 语义 Diff → Step 3: 可逆托管 Diff 预览并引导 60 秒红蓝体检"
                                    color: Theme.textMuted
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                    horizontalAlignment: Text.AlignHCenter
                                    Layout.fillWidth: true
                                }
                            }
                        }

                        // Hard-Rejected / Error State (Poisoned Pack / Bad SHA-256 / Non-Loopback)
                        Rectangle {
                            visible: Boolean(importPackCard.preview && importPackCard.preview.hasPreview && !importPackCard.preview.ok)
                            Layout.fillWidth: true
                            radius: 8
                            color: Theme.redSoft
                            border.color: Theme.redBorder
                            implicitHeight: rejectCol.implicitHeight + 18

                            ColumnLayout {
                                id: rejectCol
                                anchors.fill: parent
                                anchors.margins: 9
                                spacing: 6

                                Text {
                                    text: (studio && studio.packImportPreview.errorMessage)
                                          ? studio.packImportPreview.errorMessage
                                          : "🚨 配置包预检失败，已拒绝导入"
                                    color: Theme.redTextLight
                                    font.pixelSize: 12
                                    font.weight: Font.Medium
                                    wrapMode: Text.WordWrap
                                    Layout.fillWidth: true
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    Text {
                                        text: "错误码: " + (studio ? (studio.packImportPreview.errorCode || "rejected") : "") + " · 本地草稿与磁盘零改动"
                                        color: Theme.red
                                        font.family: Theme.fontMono
                                        font.pixelSize: 10
                                        Layout.fillWidth: true
                                    }
                                    Button {
                                        text: "清除提示"
                                        onClicked: studio.clearTeamPackPreview()
                                        contentItem: Text {
                                            text: parent.text
                                            color: Theme.textPrimary
                                            font.pixelSize: 11
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                        background: Rectangle {
                                            radius: 5
                                            implicitWidth: 68
                                            implicitHeight: 24
                                            color: Theme.bgSurface2
                                            border.color: Theme.redBorder
                                        }
                                    }
                                }
                            }
                        }

                        // Validated Preview State (Semantic Diff + Reversible Hosting Preview + Confirm)
                        ColumnLayout {
                            visible: Boolean(importPackCard.preview && importPackCard.preview.hasPreview && importPackCard.preview.ok)
                            Layout.fillWidth: true
                            spacing: 8

                            Rectangle {
                                Layout.fillWidth: true
                                radius: 8
                                color: Theme.greenSoft
                                border.color: Theme.greenBorder
                                implicitHeight: okBannerTxt.implicitHeight + 14

                                Text {
                                    id: okBannerTxt
                                    anchors.fill: parent
                                    anchors.margins: 7
                                    text: "✓ 三步安全预检通过：" + (studio ? studio.packImportPreview.sourceName : "")
                                          + " · SHA-256 " + (studio && studio.packImportPreview.sha256 ? studio.packImportPreview.sha256.slice(0, 12) : "") + "… · 0 明文凭证"
                                    color: Theme.green
                                    font.pixelSize: 11
                                    font.weight: Font.DemiBold
                                    wrapMode: Text.WordWrap
                                }
                            }

                            Text {
                                text: "可视化语义策略 Diff（尚未写入磁盘）："
                                color: Theme.textSecondary
                                font.pixelSize: 11
                                font.weight: Font.Medium
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                radius: 6
                                color: Theme.bgCode
                                border.color: Theme.border
                                implicitHeight: diffCol.implicitHeight + 16

                                ColumnLayout {
                                    id: diffCol
                                    anchors.fill: parent
                                    anchors.margins: 8
                                    spacing: 4

                                    Repeater {
                                        model: (studio && studio.packImportPreview.diffs) ? studio.packImportPreview.diffs : []
                                        delegate: Text {
                                            required property var modelData
                                            text: modelData.text || ""
                                            color: {
                                                if (modelData.kind === "add") return Theme.green
                                                if (modelData.kind === "change") return Theme.amber
                                                if (modelData.kind === "remove") return Theme.red
                                                return Theme.textSecondary
                                            }
                                            font.family: Theme.fontMono
                                            font.pixelSize: 11
                                            wrapMode: Text.WrapAnywhere
                                            Layout.fillWidth: true
                                        }
                                    }
                                }
                            }

                            Text {
                                visible: Boolean(studio && studio.packImportPreview.hostingPreviews && studio.packImportPreview.hostingPreviews.length > 0)
                                text: "推荐可逆托管 Agent（复用 Diff 确认与 SHA-256 备份）："
                                color: Theme.textSecondary
                                font.pixelSize: 11
                                font.weight: Font.Medium
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 6
                                Repeater {
                                    model: (studio && studio.packImportPreview.hostingPreviews) ? studio.packImportPreview.hostingPreviews : []
                                    delegate: Rectangle {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        radius: 6
                                        color: Theme.bgInput
                                        border.color: Theme.border
                                        implicitHeight: hostRow.implicitHeight + 12

                                        RowLayout {
                                            id: hostRow
                                            anchors.fill: parent
                                            anchors.margins: 6
                                            spacing: 8

                                            ColumnLayout {
                                                Layout.fillWidth: true
                                                spacing: 2
                                                Text {
                                                    text: modelData.agentId + " → " + modelData.targetPath
                                                    color: Theme.textPrimary
                                                    font.family: Theme.fontMono
                                                    font.pixelSize: 11
                                                    elide: Text.ElideRight
                                                    Layout.fillWidth: true
                                                }
                                                Text {
                                                    text: modelData.previewOk
                                                          ? ("原始 SHA: " + modelData.originalSha256 + " → 托管 SHA: " + modelData.proposedSha256)
                                                          : ("预览待确认: " + (modelData.errorMessage || ""))
                                                    color: Theme.textMuted
                                                    font.family: Theme.fontMono
                                                    font.pixelSize: 10
                                                    elide: Text.ElideRight
                                                    Layout.fillWidth: true
                                                }
                                            }

                                            Button {
                                                text: "预览托管 Diff"
                                                onClicked: studio.requestAgentHostingPreview(modelData.agentId)
                                                contentItem: Text {
                                                    text: parent.text
                                                    color: Theme.accentText
                                                    font.pixelSize: 11
                                                    horizontalAlignment: Text.AlignHCenter
                                                    verticalAlignment: Text.AlignVCenter
                                                }
                                                background: Rectangle {
                                                    radius: 5
                                                    implicitWidth: 88
                                                    implicitHeight: 24
                                                    color: Theme.accentSoft
                                                    border.color: Theme.accent
                                                }
                                            }
                                        }
                                    }
                                }
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Button {
                                    text: "✓ 确认导入草稿并进入 60 秒红蓝体检 →"
                                    onClicked: studio.confirmTeamPackImport()
                                    contentItem: Text {
                                        text: parent.text
                                        color: "#091124"
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    background: Rectangle {
                                        radius: 6
                                        implicitWidth: contentItem.implicitWidth + 24
                                        implicitHeight: 30
                                        color: parent.hovered ? "#739eff" : Theme.accent
                                    }
                                }
                                Button {
                                    text: "取消"
                                    onClicked: studio.clearTeamPackPreview()
                                    contentItem: Text {
                                        text: parent.text
                                        color: Theme.textSecondary
                                        font.pixelSize: 12
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    background: Rectangle {
                                        radius: 6
                                        implicitWidth: 56
                                        implicitHeight: 30
                                        color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                                        border.color: Theme.borderStrong
                                    }
                                }
                            }
                        }
                    }
                }
            }

            Item { Layout.preferredHeight: 28 }
        }
    }
}
