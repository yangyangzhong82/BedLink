// 此组件嵌入当前客户端的设置页模块，共用原生按钮、输入框和焦点系统。
const bedlinkPage = (() => {
    const { path, labels } = __BEDLINK_OPTIONS__;
    const connectionActions = {
        offline: [labels.connect, "connect"],
        connecting: [labels.cancel_connect, "disconnect"],
        retrying: [labels.retry_now, "connect"],
        online: [labels.disconnect, "disconnect"]
    };
    const originalConsoleError = console.error;
    console.error = (...args) => {
        const message = args.map(value => value && value.stack ? value.stack : String(value)).join("\n");
        if (/dpe|Settings|bedlink/i.test(message)) {
            try {
                const xhr = new XMLHttpRequest();
                const detail = encodeURIComponent(message).replace(/\./g, "%2E").slice(0, 1800);
                xhr.open("GET", path + "diag-" + detail + ".json", true);
                xhr.send();
            } catch (_) { }
        }
        originalConsoleError.apply(console, args);
    };
    function roster(h, room) {
        if (!Array.isArray(room.playerNames) || !room.playerNames.length) return null;
        return h("div", { style: { wordBreak: "break-all" } }, labels.player_names + "  " + room.playerNames.join(", "));
    }
    let serial = 0;
    function encodeAction(action) {
        return encodeURIComponent(JSON.stringify(action)).replace(
            /%([0-9a-f]{2})|([a-z0-9_.!~*'()-])/gi,
            (_, byte, character) => byte || character.charCodeAt(0).toString(16)
        );
    }
    function request(action, ticket = "") {
        return new Promise((resolve, reject) => {
            const xhr = new XMLHttpRequest();
            const file = action ? "act-" + encodeAction(action) : "state-" + ticket;
            xhr.open("GET", path + file + "." + Date.now() + "-" + (++serial) + ".json", true);
            xhr.timeout = 5000;
            xhr.onload = () => {
                try {
                    const value = JSON.parse(xhr.responseText);
                    if (value.failure) reject(value.failure);
                    else resolve(value);
                } catch (_) { reject(labels.unavailable); }
            };
            xhr.onerror = xhr.ontimeout = () => reject(labels.unavailable);
            xhr.send();
        });
    }

    function Panel({ close, react, settingsOnly = false }) {
        const t = react;
        const h = t.createElement;
        const [state, setState] = t.useState(null);
        const [settings, setSettings] = t.useState(settingsOnly);
        const [diagnostics, setDiagnostics] = t.useState(false);
        const [selectedId, setSelectedId] = t.useState("");
        const [address, setAddress] = t.useState("");
        const [automatic, setAutomatic] = t.useState(false);
        const [notice, setNotice] = t.useState("");
        const [busy, setBusy] = t.useState(false);
        const pending = t.useRef("");
        const mounted = t.useRef(false);
        const settingsInitialized = t.useRef(false);
        const joiningRoom = t.useRef("");

        t.useEffect(() => {
            mounted.current = true;
            let timer;
            async function update() {
                let status = "offline";
                try {
                    const next = await request(null, pending.current);
                    if (!mounted.current) return;
                    status = next.status;
                    setState(next);
                    if ((settingsOnly || next.status === "unconfigured") && !settingsInitialized.current) {
                        settingsInitialized.current = true;
                        setAddress(next.address);
                        setAutomatic(next.autoConnect);
                    }
                    if (pending.current && next.result && next.result.id === pending.current) {
                        pending.current = "";
                        setBusy(false);
                        setNotice(next.result.message);
                        if (next.result.saved && !settingsOnly) setSettings(false);
                        if (next.result.message) joiningRoom.current = "";
                    }
                    // 只关闭发起本次加入的面板。重新打开大厅仍可主动离房。
                    if (joiningRoom.current && !pending.current && !next.pending) {
                        if (next.room !== joiningRoom.current || next.host || next.error) {
                            joiningRoom.current = "";
                        } else if (next.joinSubmitted) {
                            joiningRoom.current = "";
                            close();
                            request({ kind: "join_panel_close", id: "close" }).catch(() => {});
                            return;
                        }
                    }
                } catch (error) {
                    if (mounted.current) setNotice(String(error));
                }
                if (mounted.current) timer = setTimeout(update, pending.current ? 200 : status === "online" ? 1000 : 2000);
            }
            update();
            return () => { mounted.current = false; clearTimeout(timer); };
        }, []);

        async function act(kind, args) {
            if (pending.current) return;
            joiningRoom.current = kind === "join" ? args.room : "";
            const id = String(Date.now()) + "-" + (++serial);
            pending.current = id;
            setBusy(true);
            setNotice("");
            try {
                await request(Object.assign({ kind, id }, args));
            } catch (error) {
                if (!mounted.current) return;
                joiningRoom.current = "";
                pending.current = "";
                setBusy(false);
                setNotice(String(error));
            }
        }

        function edit() {
            if (!state) return;
            setAddress(state.address);
            setAutomatic(state.autoConnect);
            setNotice("");
            setSettings(true);
        }
        function button(text, click, disabled, variant = "secondary") {
            return h(Cg, { onClick: click, disabled: !!disabled, variant }, text);
        }
        const gap = () => h(Ud, { size: 2 });
        const line = { display: "flex", flexDirection: "row", alignItems: "center", justifyContent: "space-between" };
        const unconfigured = state && state.status === "unconfigured";
        const showSettings = settings || unconfigured;
        const connectionAction = state && connectionActions[state.status];
        const rooms = state ? state.rooms : [];
        const selected = rooms.find(room => room.roomId === selectedId);
        const occupancy = room => room.currentPlayers + " / " + room.maxPlayers;
        function rtt(ms) {
            return Number.isFinite(ms) && ms >= 0 ? ms + " ms" : "—";
        }
        function latency(room) {
            const viewer = state.lobbyRttMs;
            const host = room.hostLobbyRttMs;
            return Number.isFinite(viewer) && Number.isFinite(host) ? rtt(viewer + host) : "—";
        }
        function openDetails(id) {
            setNotice("");
            setSelectedId(id);
        }
        function back() {
            if (diagnostics) setDiagnostics(false);
            else if (settings && !settingsOnly) setSettings(false);
            else if (selectedId) setSelectedId("");
            else close();
            setNotice("");
        }
        function roomAction(room) {
            if (state.room === room.roomId) return button(labels.leave, () => act("leave"), busy || state.pending);
            return button(room.state === "full" ? labels.full : labels.join, () => act("join", { room: room.roomId }),
                busy || state.pending || !!state.room || room.state === "full", "primary");
        }
        function roomRow(room) {
            const open = () => openDetails(room.roomId);
            return h("div", { key: room.roomId, onClick: open, style: {
                ...line, backgroundColor: "#353638", marginBottom: "0.4rem", padding: "0.6rem"
            } }, h("div", { style: { flex: 1, minWidth: 0, wordBreak: "break-all" } },
                h("div", null, room.roomName),
                h("div", null, labels.room_host + "  " + room.hostName + "   " + occupancy(room)),
                h("div", { style: { color: "#c6c6c6" } }, labels.game_version + "  " + (room.mcVersion || "—")
                    + "   " + labels.protocol + "  " + (room.protocolVersion || "—")
                    + "   " + labels.latency + "  " + latency(room)),
                roster(h, room)),
                h("div", { onClick: e => e.stopPropagation() },
                    button(labels.room_details, open, false), roomAction(room)));
        }
        function field(label, value) {
            return h("div", { style: { ...line, padding: "0.3rem 0" } },
                h("div", { style: { color: "#c6c6c6", marginRight: "1rem" } }, label),
                h("div", { style: { flexShrink: 1, wordBreak: "break-all" } }, value || "—"));
        }
        function diagnosticDetails() {
            const info = state.diagnostics;
            return h("div", { style: { flexGrow: 1, minHeight: 0, overflowY: "auto" } },
                field(labels.diag_connection, labels[state.status]),
                field(labels.protocol, info.protocol),
                field(labels.diag_last_error, info.lastError),
                field(labels.diag_reconnect, state.retryMessage || labels.diag_no_reconnect),
                field(labels.diag_room_status, labels[info.roomStatus]),
                field(labels.diag_turn, info.hasTurnConfig ? labels.diag_turn_received : labels.diag_turn_missing));
        }
        function roomDetails(room) {
            if (!room) return h("div", null, state && state.status === "online" ? labels.room_gone : "");
            return h("div", { style: { padding: "0.7rem", backgroundColor: "#353638" } },
                h("div", { style: { fontSize: "1.25rem", wordBreak: "break-all" } }, room.roomName), gap(),
                field(labels.room_host, room.hostName), field(labels.world, room.worldName),
                field(labels.mode, room.gameMode), field(labels.region, room.region),
                field(labels.game_version, room.mcVersion), field(labels.protocol, room.protocolVersion),
                field(labels.latency, latency(room)),
                field(labels.viewer_rtt, rtt(state.lobbyRttMs)), field(labels.host_rtt, rtt(room.hostLobbyRttMs)),
                field(labels.room_players, occupancy(room)), roster(h, room),
                field(labels.room_id, room.roomId), gap(), roomAction(room));
        }

        return h("div", { style: { display: "flex", flexDirection: "column", width: "100%", height: "100%",
            backgroundColor: "#202122", color: "#ffffff", padding: "1rem", boxSizing: "border-box" } },
            h("div", { style: line }, h("div", { style: { width: "22%" } },
                button(labels.back, back, busy)),
                h("div", null, diagnostics ? labels.diagnostics : unconfigured ? labels.configure : showSettings ? labels.settings
                    : selectedId ? labels.room_details : labels.title),
                h("div", { style: { width: "30%" } }, diagnostics || showSettings || selectedId
                    ? null : button(labels.settings, edit, !state || busy))), gap(),
            diagnostics ? diagnosticDetails() : h(t.Fragment, null,
                h("div", { style: line },
                    h("div", null, state ? state.retryMessage || labels[state.status] : labels.loading),
                    !showSettings && !selectedId && connectionAction
                        ? button(connectionAction[0], () => act(connectionAction[1]), busy) : null,
                    !selectedId ? button(labels.diagnostics, () => { setNotice(""); setDiagnostics(true); }, !state || busy) : null),
                state && state.error ? h("div", null, state.error) : null, gap(),
                showSettings ? h("div", null,
                    h(Og, { label: labels.address, value: address,
                        maxLength: 1024, onChange: setAddress }), gap(),
                    button(labels.auto + "  " + (automatic ? labels.on : labels.off), () => setAutomatic(!automatic), busy),
                    gap(), button(labels.apply, () => act("save", { address, automatic }), busy, "primary"))
                : h("div", { style: { flexGrow: 1, minHeight: 0, overflowY: "auto" } },
                    selectedId ? roomDetails(selected) : rooms.length ? rooms.map(roomRow)
                        : h("div", null, state && state.status === "online" ? labels.empty : ""))),
            h("div", null, notice));
    }

    function SettingsCreatePanel({ close, react }) {
        const t = react;
        const h = t.createElement;
        const [state, setState] = t.useState(null);
        const [name, setName] = t.useState("");
        const [notice, setNotice] = t.useState("");
        const [busy, setBusy] = t.useState(false);
        const pending = t.useRef("");
        const mounted = t.useRef(false);

        t.useEffect(() => {
            mounted.current = true;
            let cancelled = false;
            let timer;
            async function update() {
                let interval = 2000;
                try {
                    const next = await request(null, pending.current);
                    if (cancelled) return;
                    setState(next);
                    interval = next.pending ? 200 : next.status === "online" ? 1000 : 2000;
                    if (pending.current && next.result && next.result.id === pending.current) {
                        pending.current = "";
                        setBusy(false);
                        setNotice(next.result.message);
                    }
                } catch (error) {
                    if (!cancelled) setNotice(String(error));
                }
                if (!cancelled) timer = setTimeout(update, pending.current ? 200 : interval);
            }
            update();
            return () => {
                cancelled = true;
                mounted.current = false;
                clearTimeout(timer);
            };
        }, [busy]);

        async function act(kind, room = "") {
            if (pending.current) return;
            const id = String(Date.now()) + "-" + (++serial);
            pending.current = id;
            setBusy(true);
            setNotice("");
            try {
                await request({ kind, id, room });
            } catch (error) {
                if (!mounted.current) return;
                pending.current = "";
                setBusy(false);
                setNotice(String(error));
            }
        }

        const activeRoom = !!(state && state.host && state.room);
        const room = activeRoom && state.rooms.find(entry => entry.roomId === state.room);
        const canCreate = state && state.canCreate;
        const status = state ? state.createBlockedReason || labels[state.status] : labels.loading;
        const gap = () => h("div", { style: { height: "16px" } });
        const button = (text, onClick, disabled, primary = false) =>
            h(Cg, { onClick, disabled: !!disabled, variant: primary ? "primary" : "secondary" }, text);

        return h("div", { style: { display: "flex", flexDirection: "column", width: "100%", height: "100%",
            backgroundColor: "#202122", color: "#ffffff", padding: "1rem", boxSizing: "border-box", overflowY: "auto" } },
            h("div", { style: { wordBreak: "break-all" } }, activeRoom ? (room ? room.roomName : name.trim() || labels.room_name) : labels.create_room), gap(),
            activeRoom
                ? h("div", null,
                    h("div", { style: { wordBreak: "break-all" } }, state.publishNotice || labels.room_active), gap(),
                    room ? h("div", null,
                        h("div", { style: { wordBreak: "break-all" } }, labels.room_host + "  " + room.hostName),
                        h("div", null, labels.room_players + "  " + room.currentPlayers + " / " + room.maxPlayers),
                        roster(h, room))
                        : h("div", null, labels.loading), gap(),
                    h("div", null, labels.room_id),
                    h("div", { style: { wordBreak: "break-all" } }, state.room), gap(),
                    h("div", { style: { width: "12rem", maxWidth: "100%" } },
                        button(labels.close_room, () => act("leave"), busy || state.pending)))
                : h("div", null,
                    h(Og, { label: labels.room_name, value: name, maxLength: 48, onChange: setName }), gap(),
                    h("div", null, status), gap(),
                    button(labels.create, () => act("create", name.trim()), busy || !canCreate || !name.trim(), true)),
            notice ? h("div", null, notice) : state && state.error ? h("div", null, state.error) : null, gap(),
            h("div", { style: { width: "8rem", maxWidth: "100%" } }, button(labels.back, close, busy)));
    }

    return {
        title: labels.title,
        labels,
        Panel,
        SettingsCreatePanel
    };
})();
