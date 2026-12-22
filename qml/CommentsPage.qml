import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import ScBackend

// Comments on one track. The API returns them flat: a reply is an ordinary comment whose text starts with
// "@<permalink>: " and whose timestamp is the parent's (the composer adds the mention and the timestamp when
// the user picks Reply). rebuildThreads() puts those replies under their parent; top-level comments keep the
// API's newest-first order and every thread's replies are shown oldest-first.
Item {
    id: root

    property var track: ({})
    property var comments: []
    property var threads: []
    property var replyTo: null
    property int nextOffset: -1
    property bool loading: false
    property bool loaded: false
    property bool loadingMore: false
    property bool posting: false
    property string error: ""
    property int requestGeneration: 0
    property bool ready: false

    readonly property bool hasTrack: root.track !== null && root.track !== undefined
                                  && root.track.id !== undefined && root.track.id !== null
                                  && ("" + root.track.id) !== ""
    readonly property bool isCurrentTrack: hasTrack && Player.hasTrack
                                          && ("" + Player.current.id) === ("" + root.track.id)
    readonly property bool canComment: Api.ready && hasTrack && root.track.commentable !== false
    readonly property int maxLength: 1000

    function resetComposer() {
        replyTo = null
        if (editor.length > 0)
            editor.text = ""
        posting = false
    }

    function reload() {
        if (!hasTrack)
            return
        const gen = ++requestGeneration
        comments = []
        threads = []
        nextOffset = -1
        loaded = false
        loading = true
        loadingMore = false
        error = ""
        Qt.callLater(function() { list.positionViewAtBeginning() })
        Api.loadComments(root.track.id, 0, function(result, err) {
            if (gen !== root.requestGeneration)
                return
            root.loading = false
            root.loaded = true
            if (err) {
                root.error = err
                return
            }
            root.comments = result && result.items ? result.items : []
            root.rebuildThreads()
            root.nextOffset = result && result.nextOffset !== undefined ? result.nextOffset : -1
        })
    }

    function loadMore() {
        if (!hasTrack || loading || loadingMore || nextOffset < 0)
            return
        const gen = requestGeneration
        loadingMore = true
        Api.loadComments(root.track.id, root.nextOffset, function(result, err) {
            if (gen !== root.requestGeneration)
                return
            if (err) {
                root.loadingMore = false
                return
            }
            const items = result && result.items ? result.items : []
            if (items.length === 0) {
                root.nextOffset = -1
                root.loadingMore = false
                return
            }
            // Update the new offset and keep loadingMore set while the model is replaced: a contentY change
            // emitted by the relayout must not start a second request for the same page.
            root.nextOffset = result && result.nextOffset !== undefined ? result.nextOffset : -1
            root.comments = root.comments.concat(items)
            root.rebuildThreads()
            root.loadingMore = false
        })
    }

    function maybeMore() {
        if (!loaded || loading || loadingMore || nextOffset < 0)
            return
        if (list.contentHeight - list.contentY - list.height < 180)
            loadMore()
    }

    function mentionOf(body) {
        const m = /^@([A-Za-z0-9_-]+)/.exec((body || "").trim())
        return m ? m[1].toLowerCase() : ""
    }

    function timeOf(comment) {
        const t = Date.parse(comment.createdAt || "")
        return isNaN(t) ? 0 : t
    }

    // Builds a flat list of {comment, depth} for the ListView. A reply either carries the parentId set locally
    // when this page posts it, or mentions the parent's permalink at the same timestamp. The parent is the
    // newest earlier comment by that author at that timestamp (nested replies work the same way).
    function rebuildThreads() {
        const raw = root.comments || []
        const byId = {}
        const byAuthor = {}
        for (let i = 0; i < raw.length; ++i) {
            const c = raw[i]
            byId["" + c.id] = c
            const keys = [c.userPermalink, c.username]
            for (let k = 0; k < keys.length; ++k) {
                if (!keys[k])
                    continue
                const key = ("" + keys[k]).toLowerCase() + "|" + c.timestamp
                if (!byAuthor[key])
                    byAuthor[key] = []
                byAuthor[key].push(c)
            }
        }
        const parentOf = {}
        for (let i = 0; i < raw.length; ++i) {
            const c = raw[i]
            const cid = "" + c.id
            let pid = ""
            if (c.parentId !== undefined && c.parentId !== null && ("" + c.parentId) !== cid
                    && byId["" + c.parentId])
                pid = "" + c.parentId
            if (!pid) {
                const mention = root.mentionOf(c.body)
                if (mention) {
                    const candidates = byAuthor[mention + "|" + c.timestamp] || []
                    const ct = root.timeOf(c)
                    const cId = Number(c.id)
                    let best = null
                    let bestTime = -1
                    for (let j = 0; j < candidates.length; ++j) {
                        const candidate = candidates[j]
                        if (("" + candidate.id) === cid)
                            continue
                        const t = root.timeOf(candidate)
                        const candId = Number(candidate.id)
                        if (!(t < ct || (t === ct && candId < cId)))
                            continue
                        if (!best || t > bestTime || (t === bestTime && candId > Number(best.id))) {
                            best = candidate
                            bestTime = t
                        }
                    }
                    if (best)
                        pid = "" + best.id
                }
            }
            parentOf[cid] = pid
        }
        const children = {}
        const roots = []
        for (let i = 0; i < raw.length; ++i) {
            const c = raw[i]
            const cid = "" + c.id
            const pid = parentOf[cid]
            if (pid && byId[pid]) {
                if (!children[pid])
                    children[pid] = []
                children[pid].push(c)
            } else {
                roots.push(c)
            }
        }
        for (const key in children) {
            children[key].sort(function(a, b) {
                const ta = root.timeOf(a)
                const tb = root.timeOf(b)
                return ta !== tb ? ta - tb : Number(a.id) - Number(b.id)
            })
        }
        const out = []
        const visited = {}
        const add = function(c, depth) {
            const cid = "" + c.id
            if (visited[cid])
                return
            visited[cid] = true
            out.push({ comment: c, depth: depth })
            const kids = children[cid] || []
            for (let i = 0; i < kids.length; ++i)
                add(kids[i], depth + 1)
        }
        for (let i = 0; i < roots.length; ++i)
            add(roots[i], 0)
        // Any comment left over (for example a malformed parent reference) still has to be visible.
        for (let i = 0; i < raw.length; ++i) {
            if (!visited["" + raw[i].id])
                add(raw[i], 0)
        }
        // Replacing the model resets a ListView to the top; pages loaded below the viewport must not yank
        // the scroll position back. Restore the previous offset once the new model has been laid out.
        const oldY = list.contentY
        root.threads = out
        if (oldY > 0) {
            Qt.callLater(function() {
                const maxY = Math.max(0, list.contentHeight - list.height)
                list.contentY = Math.min(oldY, maxY)
            })
        }
    }

    function indexOfThread(id) {
        for (let i = 0; i < root.threads.length; ++i) {
            if (("" + root.threads[i].comment.id) === ("" + id))
                return i
        }
        return -1
    }

    function seekTo(comment) {
        if (!comment)
            return
        const ms = Math.max(0, Math.round(Number(comment.timestamp) || 0))
        if (root.isCurrentTrack) {
            Player.seek(ms)
            return
        }
        if (root.hasTrack)
            Player.playTrackAt(root.track, ms)
    }

    function startReply(comment) {
        if (!canComment || !comment)
            return
        replyTo = comment
        editor.forceActiveFocus()
        editor.cursorPosition = editor.length
    }

    function cancelReply() {
        replyTo = null
        editor.forceActiveFocus()
    }

    function commentTimestamp() {
        if (replyTo) {
            const t = Number(replyTo.timestamp)
            return isFinite(t) && t > 0 ? Math.round(t) : 0
        }
        if (isCurrentTrack) {
            const pos = Math.max(0, Math.round(Player.position || 0))
            const duration = Number(track.durationMs) || 0
            return duration > 0 ? Math.min(pos, duration) : pos
        }
        return 0
    }

    function post() {
        if (!canComment || posting)
            return
        const text = editor.text.trim()
        if (!text || editor.length > maxLength)
            return
        const gen = requestGeneration
        const reply = replyTo
        let body = text
        if (reply) {
            const name = reply.userPermalink || reply.username || ""
            if (name) {
                const mention = "@" + name + ": "
                if (body.indexOf(mention) !== 0)
                    body = mention + body
            }
        }
        posting = true
        Api.postComment(root.track.id, body, commentTimestamp(), function(comment, err) {
            root.posting = false
            if (err || gen !== root.requestGeneration)
                return
            if (comment && comment.id && comment.body && comment.username) {
                const added = reply ? Object.assign({}, comment, { parentId: reply.id }) : comment
                root.comments = [added].concat(root.comments)
                root.rebuildThreads()
                const id = "" + added.id
                Qt.callLater(function() {
                    const index = root.indexOfThread(id)
                    if (index >= 0)
                        list.positionViewAtIndex(index, ListView.Contain)
                })
            } else {
                root.reload()
            }
            editor.text = ""
            root.replyTo = null
        })
    }

    function dateText(iso) {
        if (!iso)
            return ""
        const d = new Date(iso)
        if (isNaN(d.getTime()))
            return ""
        return Qt.formatDate(d, "d MMM yyyy")
    }

    Component.onCompleted: {
        ready = true
        reload()
    }
    onTrackChanged: {
        if (ready) {
            resetComposer()
            reload()
        }
    }

    PageHeader {
        id: header
        page: root
        width: parent.width
        title: qsTr("Comments")
        IconButton {
            visible: !!root.track.permalinkUrl
            icon: "external"
            tip: qsTr("Open on soundcloud.com")
            onClicked: App.openExternal(root.track.permalinkUrl)
        }
        IconButton {
            icon: "refresh"
            tip: qsTr("Refresh")
            onClicked: root.reload()
        }
    }

    RowLayout {
        id: trackRow
        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Style.gutter
        anchors.rightMargin: Style.gutter
        height: 50
        spacing: 12

        ArtImage {
            Layout.preferredWidth: 40
            Layout.preferredHeight: 40
            Layout.alignment: Qt.AlignVCenter
            radius: 8
            source: root.track.artworkLarge || root.track.artwork || ""
            fallback: root.track.artworkFallback || ""
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignVCenter
            spacing: 1
            Text {
                Layout.fillWidth: true
                text: root.track.title || ""
                color: Style.ink
                font.pixelSize: 14
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }
            Text {
                Layout.fillWidth: true
                text: root.track.artist || ""
                color: Style.inkDim
                font.pixelSize: 12
                elide: Text.ElideRight
            }
        }
    }

    ColumnLayout {
        id: composerBox
        anchors.top: trackRow.bottom
        anchors.topMargin: 10
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Style.gutter
        anchors.rightMargin: Style.gutter
        spacing: 8

        Text {
            visible: !root.canComment
            Layout.fillWidth: true
            text: root.track.commentable === false ? qsTr("Comments are disabled for this track.")
                                                    : qsTr("Sign in to comment.")
            color: Style.inkDim
            font.pixelSize: 13
            wrapMode: Text.WordWrap
        }

        Rectangle {
            id: replyBar
            visible: root.canComment && root.replyTo !== null
            Layout.fillWidth: true
            Layout.preferredHeight: 30
            radius: 8
            color: Style.surface
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 4
                spacing: 6
                Icon {
                    name: "reply"
                    size: 14
                    color: Style.inkDim
                    Layout.alignment: Qt.AlignVCenter
                }
                Text {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    text: root.replyTo ? qsTr("Replying to @%1").arg(root.replyTo.username || root.replyTo.userPermalink || "") : ""
                    color: Style.ink
                    font.pixelSize: 12
                    elide: Text.ElideRight
                }
                IconButton {
                    size: 24
                    iconSize: 13
                    icon: "close"
                    tip: qsTr("Cancel reply")
                    Layout.alignment: Qt.AlignVCenter
                    onClicked: root.cancelReply()
                }
            }
        }

        RowLayout {
            visible: root.canComment
            Layout.fillWidth: true
            spacing: 10

            ArtImage {
                Layout.alignment: Qt.AlignTop
                Layout.preferredWidth: 32
                Layout.preferredHeight: 32
                round: true
                source: Api.me.artwork || ""
                fallback: Api.me.artworkLarge || ""
            }

            TextArea {
                id: editor
                Layout.fillWidth: true
                Layout.preferredHeight: 54
                enabled: !root.posting
                placeholderText: root.replyTo ? qsTr("Write a reply…") : qsTr("Write a comment…")
                placeholderTextColor: Style.inkFaint
                color: Style.ink
                selectionColor: Style.hover
                selectedTextColor: Style.ink
                font.pixelSize: 13
                wrapMode: TextEdit.Wrap
                selectByMouse: true
                leftPadding: 12
                rightPadding: 12
                topPadding: 9
                bottomPadding: 9
                background: Rectangle {
                    radius: 12
                    color: Style.raised
                    border.width: editor.activeFocus ? 1 : 0
                    border.color: Style.inkFaint
                }
                Keys.onPressed: (event) => {
                    if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                            && !(event.modifiers & Qt.ShiftModifier)) {
                        event.accepted = true
                        root.post()
                    }
                }
            }

            ActionButton {
                id: postButton
                Layout.alignment: Qt.AlignBottom
                text: root.replyTo ? qsTr("Reply") : qsTr("Comment")
                busy: root.posting
                enabled: root.canComment && !root.posting && editor.text.trim().length > 0
                         && editor.length <= root.maxLength
                onClicked: root.post()
            }
        }

        RowLayout {
            visible: root.canComment
            Layout.fillWidth: true
            spacing: 8
            Text {
                text: qsTr("at %1").arg(Style.fmtTime(root.commentTimestamp()))
                color: Style.inkFaint
                font.pixelSize: 11
                font.features: { "tnum": 1 }
            }
            Item { Layout.fillWidth: true }
            Text {
                visible: editor.length > 0
                text: editor.length + " / " + root.maxLength
                color: editor.length > root.maxLength ? Style.accent : Style.inkFaint
                font.pixelSize: 11
                font.features: { "tnum": 1 }
            }
        }
    }

    Item {
        id: listArea
        anchors.top: composerBox.bottom
        anchors.topMargin: 8
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom

        ListView {
            id: list
            anchors.fill: parent
            clip: true
            model: root.threads
            leftMargin: Style.gutter
            rightMargin: Style.gutter
            boundsBehavior: Flickable.StopAtBounds
            reuseItems: true
            ScrollBar.vertical: ScrollBar { }
            delegate: CommentRow {
                required property var modelData
                width: list.width - list.leftMargin - list.rightMargin
                comment: modelData.comment
                depth: modelData.depth
            }
            footer: Item {
                width: ListView.view.width - list.leftMargin - list.rightMargin
                // A constant footer height: changing it while the list is scrolled to the bottom made
                // ListView re-layout on every loadingMore toggle and looped the scroll position.
                height: 48
                Spinner {
                    anchors.centerIn: parent
                    visible: root.loadingMore
                    width: 22
                    height: 22
                    lineWidth: 2
                    color: Style.inkDim
                }
            }
            onContentYChanged: root.maybeMore()
            onCountChanged: Qt.callLater(root.maybeMore)
            onHeightChanged: root.maybeMore()
        }

        Spinner {
            anchors.centerIn: parent
            visible: root.loading && root.comments.length === 0
            color: Style.inkDim
        }

        Column {
            anchors.centerIn: parent
            visible: root.loaded && !root.loading && root.comments.length === 0 && !root.error
            spacing: 10
            Icon {
                anchors.horizontalCenter: parent.horizontalCenter
                name: "comment"
                size: 30
                color: Style.inkFaint
            }
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("No comments yet")
                color: Style.inkFaint
                font.pixelSize: 14
            }
        }

        Column {
            anchors.centerIn: parent
            width: Math.min(parent.width - 2 * Style.gutter, 520)
            visible: root.loaded && !root.loading && root.error !== ""
            spacing: 8
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: qsTr("Couldn't load comments (%1)").arg(root.error)
                color: Style.inkFaint
                font.pixelSize: 14
            }
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Try again")
                color: Style.accent
                font.pixelSize: 13
                font.weight: Font.Medium
                HoverHandler { id: retryHover; cursorShape: Qt.PointingHandCursor }
                TapHandler { onTapped: root.reload() }
            }
        }
    }

    component CommentRow: Item {
        id: row
        property var comment: ({})
        property int depth: 0
        readonly property int shownDepth: Math.min(depth, 3)
        readonly property int indent: shownDepth * 44

        height: rowContent.implicitHeight + 18

        Repeater {
            model: row.shownDepth
            Rectangle {
                x: (index + 1) * 44 - 16
                y: 0
                width: 1
                height: row.height
                color: Style.withAlpha(Style.ink, 0.12)
            }
        }
        Rectangle {
            x: row.indent
            anchors.bottom: parent.bottom
            width: parent.width - row.indent
            height: 1
            color: Style.surface
        }

        RowLayout {
            id: rowContent
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: row.indent
            anchors.top: parent.top
            anchors.topMargin: 9
            spacing: 12

            ArtImage {
                Layout.alignment: Qt.AlignTop
                Layout.preferredWidth: 32
                Layout.preferredHeight: 32
                round: true
                source: row.comment.artwork || ""
                fallback: row.comment.artworkFallback || ""
                HoverHandler { cursorShape: row.comment.user && row.comment.user.id > 0 ? Qt.PointingHandCursor : Qt.ArrowCursor }
                TapHandler {
                    enabled: row.comment.user && row.comment.user.id > 0
                    onTapped: App.openItem(row.comment.user)
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        Layout.fillWidth: true
                        text: row.comment.username || ""
                        color: Style.ink
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                        HoverHandler { id: userHover; cursorShape: Qt.PointingHandCursor }
                        TapHandler {
                            enabled: row.comment.user && row.comment.user.id > 0
                            onTapped: App.openItem(row.comment.user)
                        }
                    }
                    Text {
                        Layout.alignment: Qt.AlignVCenter
                        text: qsTr("at %1").arg(Style.fmtTime(row.comment.timestamp))
                        color: timeHover.hovered ? Style.ink : Style.inkFaint
                        font.pixelSize: 11
                        font.features: { "tnum": 1 }
                        font.underline: timeHover.hovered
                        HoverHandler { id: timeHover; cursorShape: Qt.PointingHandCursor }
                        TapHandler { onTapped: root.seekTo(row.comment) }
                        ToolTip.visible: timeHover.hovered
                        ToolTip.text: qsTr("Play from %1").arg(Style.fmtTime(row.comment.timestamp))
                        ToolTip.delay: Style.tipDelay
                    }
                }

                Text {
                    Layout.fillWidth: true
                    text: row.comment.body || ""
                    color: Style.ink
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                    lineHeight: 1.1
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    Text {
                        text: root.dateText(row.comment.createdAt)
                        color: Style.inkFaint
                        font.pixelSize: 11
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        visible: root.canComment
                        text: qsTr("Reply")
                        color: replyHover.hovered ? Style.ink : Style.inkDim
                        font.pixelSize: 12
                        font.weight: Font.Medium
                        HoverHandler { id: replyHover; cursorShape: Qt.PointingHandCursor }
                        TapHandler {
                            enabled: root.canComment
                            onTapped: root.startReply(row.comment)
                        }
                    }
                }
            }
        }
    }

    component ActionButton: Rectangle {
        id: button
        property string text
        property bool busy: false
        signal clicked()

        readonly property bool hovered: hover.hovered && button.enabled && !button.busy

        implicitWidth: Math.max(76, label.implicitWidth + 28)
        implicitHeight: 34
        width: implicitWidth
        height: implicitHeight
        radius: 9
        color: button.busy ? Style.withAlpha(Style.accent, 0.7)
                           : (!button.enabled ? Style.raised : (hovered ? Style.accentHover : Style.accent))
        Behavior on color { ColorAnimation { duration: 120 } }

        Text {
            id: label
            anchors.centerIn: parent
            text: button.busy ? qsTr("Posting…") : button.text
            color: button.enabled || button.busy ? Style.onAccent : Style.inkFaint
            font.pixelSize: 13
            font.weight: Font.DemiBold
        }
        HoverHandler {
            id: hover
            cursorShape: button.enabled && !button.busy ? Qt.PointingHandCursor : Qt.ArrowCursor
        }
        TapHandler {
            enabled: button.enabled && !button.busy
            onTapped: button.clicked()
        }
    }
}
