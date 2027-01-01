import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Production X-Ray Inspector v1 (Zero-Plaintext Red-Line Component).
// Reusable as Tab 2 inside any traffic inspection drawer.
// Strictly renders stripped header NAMES, policy fence decisions, and redacted
// structural skeletons — NEVER raw prompts, source code, or real secret values.
Item {
    id: xrayRoot

    property var xrayData: ({})
    signal openSandboxRequested()
    signal refreshRequested()

    readonly property bool hasData: Boolean(xrayData && xrayData.hasData)
    readonly property bool isBlocked: Boolean(xrayData && xrayData.blockedZeroEgress)
    readonly property bool isAuditOnlyPass: Boolean(xrayData && xrayData.auditLoggedConfidential)

    ColumnLayout {
        anchors.fill: parent
        spacing: 10

        // Permanent Zero-Plaintext Red-Line Badge
        Rectangle {
            Layout.fillWidth: true
            radius: 8
            color: Theme.greenSoft
            border.color: Theme.greenBorder
            implicitHeight: redlineRow.implicitHeight + 16

            RowLayout {
                id: redlineRow
                anchors.fill: parent
                anchors.margins: 8
                spacing: 8

                Text {
                    text: "🔒"
                    font.pixelSize: 13
                    Layout.alignment: Qt.AlignTop
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Text {
                        text: (xrayData && xrayData.redlineBadgeText)
                              ? xrayData.redlineBadgeText
                              : "🔒 全局安全红线已锁死：真实生产流量零明文进 GUI"
                        color: Theme.green
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                        wrapMode: Text.WordWrap
                        Layout.fillWidth: true
                    }

                    Text {
                        text: "真实生产流量绝不向 Studio 传输源码或真实密钥原文，仅展示被 should_strip_downstream_auth_header 剥离的 Header 键名、围栏判定与脱敏结构骨架。"
                        color: Theme.textSecondary
                        font.pixelSize: 10
                        wrapMode: Text.WordWrap
                        Layout.fillWidth: true
                    }
                }
            }
        }

        // Empty State
        Rectangle {
            visible: !xrayRoot.hasData
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: 8
            color: Theme.bgSurface
            border.color: Theme.border

            ColumnLayout {
                anchors.centerIn: parent
                width: Math.min(parent.width - 32, 320)
                spacing: 8

                Text {
                    text: "🔬 暂无可选的生产脱敏轨迹"
                    color: Theme.textPrimary
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                    Layout.alignment: Qt.AlignHCenter
                }
                Text {
                    text: "可点击「刷新轨迹」拉取 cf_traffic_redacted 摘要，或运行 60 秒红蓝自检生成带 synthetic_self_test: true 标记的演练轨迹。"
                    color: Theme.textMuted
                    font.pixelSize: 11
                    wrapMode: Text.WordWrap
                    horizontalAlignment: Text.AlignHCenter
                    Layout.fillWidth: true
                }
                Button {
                    text: "↻ 刷新生产轨迹"
                    Layout.alignment: Qt.AlignHCenter
                    onClicked: xrayRoot.refreshRequested()
                    contentItem: Text {
                        text: parent.text
                        color: Theme.textPrimary
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        implicitWidth: 116
                        implicitHeight: 28
                        color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                        border.color: Theme.borderStrong
                    }
                }
            }
        }

        // Normal & Blocked Split-Pane View
        ScrollView {
            visible: xrayRoot.hasData
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth
            clip: true

            ColumnLayout {
                width: parent.width
                spacing: 10

                // Metadata chips bar
                Flow {
                    Layout.fillWidth: true
                    spacing: 6

                    Rectangle {
                        radius: 6
                        color: Theme.bgSurface2
                        border.color: Theme.border
                        implicitWidth: seqChip.implicitWidth + 14
                        implicitHeight: 22
                        Text {
                            id: seqChip
                            anchors.centerIn: parent
                            text: "seq #" + (xrayData.seq || 0) + " · rev #" + (xrayData.policyRev || 0)
                            color: Theme.textSecondary
                            font.family: Theme.fontMono
                            font.pixelSize: 10
                        }
                    }

                    Rectangle {
                        radius: 6
                        color: Theme.tierBg(xrayData.trustTier || "personal_paid")
                        border.color: Theme.tierBorder(xrayData.trustTier || "personal_paid")
                        implicitWidth: tierChip.implicitWidth + 14
                        implicitHeight: 22
                        Text {
                            id: tierChip
                            anchors.centerIn: parent
                            text: (xrayData.trustTierCode || "Tier") + " · " + (xrayData.upstreamId || "-")
                            color: Theme.tierFg(xrayData.trustTier || "personal_paid")
                            font.pixelSize: 10
                            font.weight: Font.DemiBold
                        }
                    }

                    Rectangle {
                        visible: Boolean(xrayData.syntheticSelfTest)
                        radius: 6
                        color: Theme.indigoSoft
                        border.color: Theme.indigoBorder
                        implicitWidth: synChip.implicitWidth + 14
                        implicitHeight: 22
                        Text {
                            id: synChip
                            anchors.centerIn: parent
                            text: "🧪 synthetic_self_test: true"
                            color: Theme.indigoText
                            font.family: Theme.fontMono
                            font.pixelSize: 10
                        }
                    }

                    Rectangle {
                        visible: xrayRoot.isAuditOnlyPass
                        radius: 6
                        color: Theme.amberSoft
                        border.color: Theme.amberBorder
                        implicitWidth: auditChip.implicitWidth + 14
                        implicitHeight: 22
                        Text {
                            id: auditChip
                            anchors.centerIn: parent
                            text: "⚠️ Audit-Only 试运行放行"
                            color: Theme.amber
                            font.pixelSize: 10
                            font.weight: Font.DemiBold
                        }
                    }
                }

                // Split Pane: Left (Ingress Stripped Header Names & Redacted Skeleton) vs Right (Egress / Zero-Egress Shield)
                GridLayout {
                    Layout.fillWidth: true
                    columns: xrayRoot.width >= 400 ? 2 : 1
                    columnSpacing: 10
                    rowSpacing: 10

                    // LEFT PANE: Ingress Redacted Summary (Local)
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        Layout.alignment: Qt.AlignTop
                        radius: 8
                        color: Theme.bgCode
                        border.color: Theme.border
                        implicitHeight: leftPaneCol.implicitHeight

                        ColumnLayout {
                            id: leftPaneCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            spacing: 0

                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 30
                                color: Theme.bgSurface2
                                radius: 8

                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    Text {
                                        text: "📥 入站摘要 (Local)"
                                        color: Theme.textPrimary
                                        font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        elide: Text.ElideRight
                                    }
                                    Text {
                                        text: xrayData.ingressProto || "openai_chat"
                                        color: Theme.textMuted
                                        font.family: Theme.fontMono
                                        font.pixelSize: 10
                                    }
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.margins: 10
                                spacing: 6

                                Text {
                                    text: "已剥离敏感 Header 键名（绝无原值）："
                                    color: Theme.textMuted
                                    font.pixelSize: 10
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    radius: 6
                                    color: (xrayData.strippedHeaders && xrayData.strippedHeaders.length > 0)
                                           ? Theme.redSoft
                                           : Theme.bgInput
                                    border.color: (xrayData.strippedHeaders && xrayData.strippedHeaders.length > 0)
                                                  ? Theme.redBorder
                                                  : Theme.border
                                    implicitHeight: strippedText.implicitHeight + 12

                                    Text {
                                        id: strippedText
                                        anchors.fill: parent
                                        anchors.margins: 6
                                        text: xrayData.ingressHeaderLines || "(无敏感下游 Header)"
                                        color: (xrayData.strippedHeaders && xrayData.strippedHeaders.length > 0)
                                               ? Theme.redTextLight
                                               : Theme.textMuted
                                        font.family: Theme.fontMono
                                        font.pixelSize: 10
                                        wrapMode: Text.WrapAnywhere
                                    }
                                }

                                Text {
                                    text: "脱敏结构骨架："
                                    color: Theme.textMuted
                                    font.pixelSize: 10
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: xrayData.ingressSkeletonJson || "{}"
                                    color: "#cbd5e1"
                                    font.family: Theme.fontMono
                                    font.pixelSize: 10
                                    wrapMode: Text.WrapAnywhere
                                }
                            }
                        }
                    }

                    // RIGHT PANE: Egress Replaced State OR Dark-Red Diagonal-Stripe 0 Bytes Shield
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        Layout.alignment: Qt.AlignTop
                        radius: 8
                        color: xrayRoot.isBlocked ? "#240d13" : Theme.bgCode
                        border.color: xrayRoot.isBlocked ? Theme.redBorder : Theme.border
                        implicitHeight: Math.max(leftPaneCol.implicitHeight, rightPaneCol.implicitHeight)
                        clip: true

                        // Diagonal crimson warning stripes when request was fail_closed blocked
                        Canvas {
                            visible: xrayRoot.isBlocked
                            anchors.fill: parent
                            onPaint: {
                                var ctx = getContext("2d")
                                ctx.clearRect(0, 0, width, height)
                                ctx.fillStyle = "#260d12"
                                ctx.fillRect(0, 0, width, height)
                                ctx.strokeStyle = "rgba(248, 113, 113, 0.16)"
                                ctx.lineWidth = 8
                                var step = 22
                                for (var x = -height; x < width + height; x += step) {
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
                            id: rightPaneCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            spacing: 0

                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 30
                                color: xrayRoot.isBlocked ? "#3b1219" : Theme.bgSurface2
                                radius: 8

                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    Text {
                                        text: "📤 云端出站 (Egress)"
                                        color: xrayRoot.isBlocked ? Theme.redTextLight : Theme.textPrimary
                                        font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        elide: Text.ElideRight
                                    }
                                    Text {
                                        text: xrayRoot.isBlocked ? "BLOCKED" : (xrayData.trustTierCode || "")
                                        color: xrayRoot.isBlocked ? Theme.red : Theme.green
                                        font.family: Theme.fontMono
                                        font.pixelSize: 10
                                        font.weight: Font.Bold
                                    }
                                }
                            }

                            // BLOCKED: 0 Bytes Sent to Upstream Physical Interception Shield
                            ColumnLayout {
                                visible: xrayRoot.isBlocked
                                Layout.fillWidth: true
                                Layout.margins: 18
                                spacing: 6

                                Text {
                                    text: "🛡️"
                                    font.pixelSize: 28
                                    Layout.alignment: Qt.AlignHCenter
                                }

                                Text {
                                    text: xrayData.shieldHeadline || "0 Bytes Sent to Upstream"
                                    color: Theme.redTextLight
                                    font.pixelSize: 14
                                    font.weight: Font.Bold
                                    Layout.alignment: Qt.AlignHCenter
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    radius: 6
                                    color: "#45141c"
                                    border.color: Theme.redBorder
                                    implicitHeight: shieldCodeTxt.implicitHeight + 10
                                    Text {
                                        id: shieldCodeTxt
                                        anchors.fill: parent
                                        anchors.margins: 5
                                        text: xrayData.shieldCode || "HTTP 400 · fail_closed"
                                        color: Theme.red
                                        font.family: Theme.fontMono
                                        font.pixelSize: 10
                                        font.weight: Font.DemiBold
                                        wrapMode: Text.WrapAnywhere
                                        horizontalAlignment: Text.AlignHCenter
                                    }
                                }

                                Text {
                                    text: xrayData.shieldDetail || "已在 L1B 安全护栏物理截断，未建立上游外发载荷。"
                                    color: "#fca5a5"
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                    horizontalAlignment: Text.AlignHCenter
                                    Layout.fillWidth: true
                                }
                            }

                            // ALLOWED: Egress Replaced Credential & Redacted Skeleton
                            ColumnLayout {
                                visible: !xrayRoot.isBlocked
                                Layout.fillWidth: true
                                Layout.margins: 10
                                spacing: 6

                                Text {
                                    text: "出站凭证替换态："
                                    color: Theme.textMuted
                                    font.pixelSize: 10
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    radius: 6
                                    color: Theme.greenSoft
                                    border.color: Theme.greenBorder
                                    implicitHeight: egressHdrTxt.implicitHeight + 12

                                    Text {
                                        id: egressHdrTxt
                                        anchors.fill: parent
                                        anchors.margins: 6
                                        text: xrayData.egressHeaderLines || ""
                                        color: Theme.green
                                        font.family: Theme.fontMono
                                        font.pixelSize: 10
                                        wrapMode: Text.WrapAnywhere
                                    }
                                }

                                Text {
                                    text: "出站脱敏骨架："
                                    color: Theme.textMuted
                                    font.pixelSize: 10
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: xrayData.egressSkeletonJson || "{}"
                                    color: "#cbd5e1"
                                    font.family: Theme.fontMono
                                    font.pixelSize: 10
                                    wrapMode: Text.WrapAnywhere
                                }
                            }
                        }
                    }
                }

                // Bottom link to Policy Drill Sandbox
                Rectangle {
                    Layout.fillWidth: true
                    radius: 8
                    color: Theme.bgSurface
                    border.color: Theme.border
                    implicitHeight: jumpRow.implicitHeight + 16

                    RowLayout {
                        id: jumpRow
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 8

                        Text {
                            text: "想用合成假样本实时预览明文脱敏与信任域围栏判定？"
                            color: Theme.textSecondary
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }

                        Button {
                            text: "去演练沙盒体验 →"
                            onClicked: xrayRoot.openSandboxRequested()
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
                                implicitWidth: 122
                                implicitHeight: 26
                                color: parent.hovered ? "#739eff" : Theme.accent
                            }
                        }
                    }
                }
            }
        }
    }
}
