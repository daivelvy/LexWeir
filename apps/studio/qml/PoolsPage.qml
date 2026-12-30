import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: poolsPage

    readonly property var tierDefinitions: [
        {
            id: "local_private",
            code: "Tier 0",
            name: "本地 / 内网私有",
            desc: "允许处理 @confidential、.env.prod 与私有源码，数据不出内网"
        },
        {
            id: "enterprise_zdr",
            code: "Tier 1",
            name: "企业零留存 (ZDR)",
            desc: "企业付费零数据留存 API，允许处理 @confidential"
        },
        {
            id: "personal_paid",
            code: "Tier 2",
            name: "个人付费账号池",
            desc: "多账号轮询 / 限流切换；默认禁止 @confidential 流入"
        },
        {
            id: "web_session_sidecar",
            code: "Tier 3",
            name: "免费 / Web Sidecar 白嫖池",
            desc: "强制剥离下游鉴权头 + 高敏围栏 fail-closed (403)"
        }
    ]

    ScrollView {
        id: poolsScroll
        anchors.fill: parent
        contentWidth: availableWidth
        clip: true

        ColumnLayout {
            width: Math.max(320, poolsScroll.availableWidth - 36)
            x: 18
            y: 16
            spacing: 12

            // Page Header (wraps action buttons cleanly at narrow 1120px width with drawer open)
            Flow {
                Layout.fillWidth: true
                spacing: 10

                ColumnLayout {
                    width: Math.min(parent.width, poolsPage.width >= 660 ? parent.width - 246 : parent.width)
                    spacing: 2
                    Text {
                        text: "账号池与信任分级 (Pools & Trust Tiers)"
                        color: Theme.textPrimary
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                    Text {
                        text: "按安全信任域隔离多账号池；常规流量可自由轮询，高敏流量硬锁在高信任域。"
                        color: Theme.textSecondary
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                        Layout.fillWidth: true
                    }
                }

                RowLayout {
                    spacing: 8
                    Button {
                        text: "⚡ 全部轻探活"
                        onClicked: studio.probeAllUpstreams()
                        contentItem: Text {
                            text: parent.text
                            color: Theme.textPrimary
                            font.pixelSize: 12
                            font.weight: Font.Medium
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6
                            implicitWidth: 108
                            implicitHeight: 30
                            color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                            border.color: Theme.borderStrong
                        }
                    }

                    Button {
                        text: "+ 添加上游账号"
                        onClicked: studio.addUpstream()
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
                            implicitWidth: 116
                            implicitHeight: 30
                            color: parent.hovered ? "#739eff" : Theme.accent
                        }
                    }
                }
            }

            // Global Cross-Tier Failover Guardrail Bar
            Rectangle {
                Layout.fillWidth: true
                radius: 10
                color: Theme.bgSurface
                border.color: Theme.borderStrong
                implicitHeight: guardrailRow.implicitHeight + 22

                RowLayout {
                    id: guardrailRow
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 12

                    Rectangle {
                        width: 34
                        height: 34
                        radius: 8
                        color: Theme.greenSoft
                        Text {
                            anchors.centerIn: parent
                            text: "🛡️"
                            font.pixelSize: 16
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        spacing: 3

                        RowLayout {
                            spacing: 8
                            Text {
                                text: "禁止高敏流量跨级 Failover"
                                color: Theme.textPrimary
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }
                            Rectangle {
                                radius: 5
                                implicitHeight: 19
                                implicitWidth: guardChipText.implicitWidth + 14
                                color: (studio && studio.noCrossTierFailoverLocked)
                                       ? Theme.indigoSoft
                                       : Theme.greenSoft
                                border.color: (studio && studio.noCrossTierFailoverLocked)
                                              ? Theme.indigoBorder
                                              : Theme.greenBorder
                                Text {
                                    id: guardChipText
                                    anchors.centerIn: parent
                                    text: (studio && studio.noCrossTierFailoverLocked)
                                          ? "🔒 企业强制锁定"
                                          : "Fail-Closed"
                                    color: (studio && studio.noCrossTierFailoverLocked)
                                           ? Theme.indigoText
                                           : Theme.green
                                    font.pixelSize: 11
                                }
                            }
                        }

                        Text {
                            text: "命中 @confidential / .env.prod / PEM 私钥时硬锁在 Tier 0~1，绝不自动降级到 Tier 2~3（否则返回 403 / 400 fail-closed）。"
                            color: Theme.textSecondary
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }

                    // Custom Switch Toggle
                    Rectangle {
                        width: 38
                        height: 20
                        radius: 10
                        opacity: (studio && studio.noCrossTierFailoverLocked) ? 0.55 : 1.0
                        color: (studio && studio.noCrossTierFailover) ? Theme.green : "#333b52"

                        Rectangle {
                            width: 16
                            height: 16
                            radius: 8
                            y: 2
                            x: (studio && studio.noCrossTierFailover) ? 20 : 2
                            color: "#ffffff"
                            Behavior on x { NumberAnimation { duration: 130 } }
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: (studio && studio.noCrossTierFailoverLocked)
                                         ? Qt.ForbiddenCursor
                                         : Qt.PointingHandCursor
                            onClicked: studio.toggleNoCrossTierFailover()
                        }
                    }
                }
            }

            // Tier 0..3 Vertical Swimlanes
            Repeater {
                model: poolsPage.tierDefinitions

                delegate: Rectangle {
                    id: tierLane
                    required property var modelData
                    readonly property var laneUpstreams: {
                        // Depend explicitly on studio.upstreams for reactive updates
                        var _dep = studio ? studio.upstreams : []
                        return studio ? studio.upstreamsForTier(modelData.id) : []
                    }

                    Layout.fillWidth: true
                    radius: 10
                    color: Theme.bgSurface
                    border.color: Theme.border
                    implicitHeight: laneCol.implicitHeight

                    ColumnLayout {
                        id: laneCol
                        anchors.left: parent.left
                        anchors.right: parent.right
                        spacing: 0

                        // Lane Header
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: 40
                            color: "#08ffffff"
                            radius: 10

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 14
                                anchors.rightMargin: 14
                                spacing: 8

                                Rectangle {
                                    radius: 6
                                    implicitHeight: 22
                                    implicitWidth: tierPillText.implicitWidth + 16
                                    color: Theme.tierBg(modelData.id)
                                    border.color: Theme.tierBorder(modelData.id)
                                    Text {
                                        id: tierPillText
                                        anchors.centerIn: parent
                                        text: modelData.code + " · " + modelData.name
                                        color: Theme.tierFg(modelData.id)
                                        font.pixelSize: 11
                                        font.weight: Font.Bold
                                    }
                                }

                                Text {
                                    text: modelData.desc
                                    color: Theme.textSecondary
                                    font.pixelSize: 12
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }

                                Text {
                                    text: tierLane.laneUpstreams.length + " 个上游"
                                    color: Theme.textMuted
                                    font.family: Theme.fontMono
                                    font.pixelSize: 11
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

                        // Lane Items
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.margins: 8
                            spacing: 7

                            Text {
                                visible: tierLane.laneUpstreams.length === 0
                                text: "当前信任域暂无上游账号"
                                color: Theme.textMuted
                                font.pixelSize: 12
                                leftPadding: 8
                                topPadding: 6
                                bottomPadding: 6
                            }

                            Repeater {
                                model: tierLane.laneUpstreams

                                delegate: Rectangle {
                                    id: upCard
                                    required property var modelData
                                    readonly property bool isSelected: studio && studio.selectedUpstreamId === modelData.id

                                    Layout.fillWidth: true
                                    radius: 8
                                    opacity: modelData.enabled ? 1.0 : 0.56
                                    color: isSelected ? "#105b8cff" : Theme.bgInput
                                    border.color: isSelected ? Theme.accent : (cardHover.containsMouse ? Theme.borderStrong : Theme.border)
                                    implicitHeight: cardCol.implicitHeight + 20

                                    MouseArea {
                                        id: cardHover
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: studio.selectUpstream(modelData.id)
                                    }

                                    ColumnLayout {
                                        id: cardCol
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.top: parent.top
                                        anchors.margins: 10
                                        spacing: 8

                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 10

                                            Rectangle {
                                                width: 8
                                                height: 8
                                                radius: 4
                                                color: {
                                                    if (modelData.health === "ok") return Theme.green
                                                    if (modelData.health === "warn") return Theme.amber
                                                    return Theme.red
                                                }
                                            }

                                            ColumnLayout {
                                                Layout.fillWidth: true
                                                Layout.minimumWidth: 0
                                                spacing: 3

                                                Flow {
                                                    Layout.fillWidth: true
                                                    Layout.minimumWidth: 0
                                                    spacing: 6

                                                    Text {
                                                        text: modelData.id
                                                        color: Theme.textPrimary
                                                        font.family: Theme.fontMono
                                                        font.pixelSize: 13
                                                        font.weight: Font.DemiBold
                                                    }

                                                    Rectangle {
                                                        radius: 5
                                                        color: Theme.bgSurface2
                                                        border.color: Theme.border
                                                        implicitHeight: 19
                                                        implicitWidth: protoLbl.implicitWidth + 12
                                                        Text {
                                                            id: protoLbl
                                                            anchors.centerIn: parent
                                                            text: modelData.protocol
                                                            color: Theme.textSecondary
                                                            font.pixelSize: 11
                                                        }
                                                    }

                                                    Rectangle {
                                                        radius: 5
                                                        color: Theme.bgSurface2
                                                        border.color: Theme.border
                                                        implicitHeight: 19
                                                        implicitWidth: toolLbl.implicitWidth + 12
                                                        Text {
                                                            id: toolLbl
                                                            anchors.centerIn: parent
                                                            text: modelData.toolMode
                                                            color: Theme.textSecondary
                                                            font.pixelSize: 11
                                                        }
                                                    }

                                                    Rectangle {
                                                        visible: modelData.plugin.length > 0
                                                        radius: 5
                                                        color: Theme.indigoSoft
                                                        border.color: Theme.indigoBorder
                                                        implicitHeight: 19
                                                        implicitWidth: plugLbl.implicitWidth + 12
                                                        Text {
                                                            id: plugLbl
                                                            anchors.centerIn: parent
                                                            text: "plugin: " + modelData.plugin
                                                            color: Theme.indigoText
                                                            font.pixelSize: 11
                                                        }
                                                    }

                                                    Rectangle {
                                                        visible: modelData.locked
                                                        radius: 5
                                                        color: Theme.indigoSoft
                                                        border.color: Theme.indigoBorder
                                                        implicitHeight: 19
                                                        implicitWidth: lockLbl.implicitWidth + 12
                                                        Text {
                                                            id: lockLbl
                                                            anchors.centerIn: parent
                                                            text: "🔒 企业托管"
                                                            color: Theme.indigoText
                                                            font.pixelSize: 11
                                                        }
                                                    }

                                                    Rectangle {
                                                        visible: modelData.health === "warn" || modelData.inCooldown
                                                        radius: 5
                                                        color: Theme.amberSoft
                                                        border.color: Theme.amberBorder
                                                        implicitHeight: 19
                                                        implicitWidth: cdLbl.implicitWidth + 12
                                                        Text {
                                                            id: cdLbl
                                                            anchors.centerIn: parent
                                                            text: "429 冷却中"
                                                            color: Theme.amber
                                                            font.pixelSize: 11
                                                        }
                                                    }
                                                }

                                                Text {
                                                    text: modelData.endpointSummary + "  ·  auth: " + modelData.authMode + "  ·  权重 " + modelData.weight
                                                    color: Theme.textSecondary
                                                    font.family: Theme.fontMono
                                                    font.pixelSize: 11
                                                    elide: Text.ElideRight
                                                    Layout.fillWidth: true
                                                    Layout.minimumWidth: 0
                                                }
                                            }

                                            Text {
                                                text: modelData.latencyMs >= 0 ? (modelData.latencyMs + "ms") : "--"
                                                color: Theme.textSecondary
                                                font.family: Theme.fontMono
                                                font.pixelSize: 11
                                                Layout.preferredWidth: 42
                                                horizontalAlignment: Text.AlignRight
                                            }

                                            Button {
                                                text: "测速"
                                                onClicked: studio.probeUpstream(modelData.id)
                                                contentItem: Text {
                                                    text: parent.text
                                                    color: Theme.textPrimary
                                                    font.pixelSize: 11
                                                    horizontalAlignment: Text.AlignHCenter
                                                    verticalAlignment: Text.AlignVCenter
                                                }
                                                background: Rectangle {
                                                    radius: 5
                                                    implicitWidth: 46
                                                    implicitHeight: 24
                                                    color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                                                    border.color: Theme.borderStrong
                                                }
                                            }

                                            // Enable/Disable Switch
                                            Rectangle {
                                                width: 36
                                                height: 20
                                                radius: 10
                                                opacity: modelData.locked ? 0.5 : 1.0
                                                color: modelData.enabled ? Theme.green : "#333b52"

                                                Rectangle {
                                                    width: 16
                                                    height: 16
                                                    radius: 8
                                                    y: 2
                                                    x: modelData.enabled ? 18 : 2
                                                    color: "#ffffff"
                                                    Behavior on x { NumberAnimation { duration: 120 } }
                                                }

                                                MouseArea {
                                                    anchors.fill: parent
                                                    cursorShape: modelData.locked ? Qt.ForbiddenCursor : Qt.PointingHandCursor
                                                    onClicked: studio.toggleUpstreamEnabled(modelData.id)
                                                }
                                            }
                                        }

                                        // Inline Error / Cooldown Bar
                                        Rectangle {
                                            visible: modelData.errorMsg.length > 0
                                            Layout.fillWidth: true
                                            radius: 6
                                            color: Theme.redSoft
                                            border.color: Theme.redBorder
                                            implicitHeight: errRow.implicitHeight + 14

                                            RowLayout {
                                                id: errRow
                                                anchors.fill: parent
                                                anchors.margins: 7
                                                spacing: 8

                                                Text {
                                                    text: "⚠️ " + modelData.errorMsg
                                                    color: Theme.redTextLight
                                                    font.pixelSize: 12
                                                    wrapMode: Text.WordWrap
                                                    Layout.fillWidth: true
                                                }

                                                Button {
                                                    visible: modelData.health === "err"
                                                    enabled: !modelData.locked
                                                    text: "从剪贴板更新 Cookie"
                                                    onClicked: studio.importCookieFromClipboard(modelData.id)
                                                    contentItem: Text {
                                                        text: parent.text
                                                        color: Theme.textPrimary
                                                        font.pixelSize: 11
                                                        horizontalAlignment: Text.AlignHCenter
                                                        verticalAlignment: Text.AlignVCenter
                                                    }
                                                    background: Rectangle {
                                                        radius: 5
                                                        implicitWidth: 132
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
                        }
                    }
                }
            }

            Item { Layout.preferredHeight: 20 }
        }
    }
}
