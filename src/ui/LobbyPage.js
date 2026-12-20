// 此组件嵌入当前客户端的设置页模块，共用原生按钮、输入框和焦点系统。
const bedlinkPage = (() => {
    const { path, language, labels: initialLabels } = __BEDLINK_OPTIONS__;
    const connectionActions = {
        offline: ["connect", "connect"],
        connecting: ["cancel_connect", "disconnect"],
        retrying: ["retry_now", "connect"],
        online: ["disconnect", "disconnect"]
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

    const column = { display: "flex", flexDirection: "column", minWidth: 0 };
    const row = { display: "flex", flexDirection: "row", alignItems: "center", minWidth: 0 };
    const grow = { flexGrow: 1, flexShrink: 1, minWidth: 0 };
    const wrap = { wordBreak: "break-all" };
    const muted = { color: "#d0d1d4", fontSize: "1.4rem" };
    const heading = { ...wrap, fontSize: "2rem" };
    const card = { ...column, backgroundColor: "#313233", padding: "1.2rem", marginBottom: "0.8rem" };
    const actionWidth = { width: "16rem", maxWidth: "100%", flexShrink: 0 };
    const occupancy = room => room.currentPlayers + " / " + room.maxPlayers;

    function controls(h) {
        const gap = () => h(Ud, { size: 2 });
        const button = (text, onClick, disabled, variant = "secondary") =>
            h(Cg, { onClick, disabled: !!disabled, variant }, text);

        function page(view, title, back, tools, ...children) {
            const side = { ...actionWidth, maxWidth: "30%" };
            const body = h("div", { style: { ...column, flexGrow: 1, flexShrink: 0, padding: "0.8rem" } }, ...children);
            // 原版 ScrollView 处理滚轮、拖动和焦点跟随。只在切换页面时重置滚动位置。
            const scroll = typeof qp === "function"
                ? h(qp, { key: view, checkForDynamicScrollArea: true }, body)
                : h("div", { key: view, style: { ...column, flex: 1, minHeight: 0, overflowY: "auto" } }, body);
            return h("div", { style: { ...column, width: "100%", height: "100%", minHeight: 0,
                backgroundColor: "#1e1e1f", color: "#ffffff", boxSizing: "border-box", overflow: "hidden" } },
                h("div", { style: { ...row, flexShrink: 0, padding: "0.8rem 1.2rem", backgroundColor: "#313233" } },
                    h("div", { style: side }, back),
                    h("div", { style: { ...grow, fontSize: "2rem", textAlign: "center" } }, title),
                    h("div", { style: side }, tools)),
                h("div", { style: { ...column, flex: 1, minHeight: 0, padding: "0 0.8rem" } }, scroll));
        }
        function message(text, error = false) {
            return text ? h("div", { style: { ...wrap, padding: "0.8rem", marginBottom: "0.8rem",
                backgroundColor: error ? "#542326" : "#353638", color: error ? "#ffb8b8" : "#ffffff" } }, text) : null;
        }
        function field(label, value) {
            return h("div", { style: { ...row, padding: "0.7rem 0", borderBottom: "0.2rem solid #48494a" } },
                h("div", { style: { ...muted, width: "38%", paddingRight: "0.8rem" } }, label),
                h("div", { style: { ...grow, ...wrap, flexBasis: 0, textAlign: "right" } }, value || "—"));
        }
        function roster(room) {
            if (!Array.isArray(room.playerNames) || !room.playerNames.length) return null;
            return h("div", { style: { ...muted, ...wrap, marginTop: "0.6rem" } },
                labels.player_names + "  " + room.playerNames.join(", "));
        }
        return { page, button, gap, message, field, roster };
    }
    let serial = 0;
    let savedLayout = "list";
    try {
        if (typeof localStorage !== "undefined" && localStorage.getItem("bedlink.roomLayout") === "grid") {
            savedLayout = "grid";
        }
    } catch (_) { }
    function gridColumns() {
        if (typeof window === "undefined") return 3;
        const rem = typeof getComputedStyle === "function" && typeof document !== "undefined" && document.documentElement
            ? parseFloat(getComputedStyle(document.documentElement).fontSize) || 10
            : 10;
        const widthRem = window.innerWidth / rem;
        if (widthRem >= 136) return 4;
        if (widthRem >= 102) return 3;
        if (widthRem >= 68) return 2;
        return 1;
    }
    function encodeAction(action) {
        return encodeURIComponent(JSON.stringify(action)).replace(
            /%([0-9a-f]{2})|([a-z0-9_.!~*'()-])/gi,
            (_, byte, character) => byte || character.charCodeAt(0).toString(16)
        );
    }
    function requestFile(file, unavailable) {
        return new Promise((resolve, reject) => {
            const xhr = new XMLHttpRequest();
            xhr.open("GET", path + file + "." + Date.now() + "-" + (++serial) + ".json", true);
            xhr.timeout = 5000;
            xhr.onload = () => {
                try {
                    const value = JSON.parse(xhr.responseText);
                    if (value.failure) reject(value.failure);
                    else resolve(value);
                } catch (_) { reject(unavailable); }
            };
            xhr.onerror = xhr.ontimeout = () => reject(unavailable);
            xhr.send();
        });
    }

    function useLabels(react) {
        const [labels, setLabels] = react.useState(initialLabels);
        react.useEffect(() => {
            let active = true;
            let current = language;
            let timer;
            async function update() {
                try {
                    const next = await requestFile("labels-" + encodeURIComponent(current), initialLabels.unavailable);
                    if (active && next.labels) {
                        current = next.language;
                        setLabels(next.labels);
                    }
                } catch (_) { }
                if (active) timer = setTimeout(update, 1500);
            }
            update();
            return () => { active = false; clearTimeout(timer); };
        }, []);
        return labels;
    }

    function request(action, ticket = "") {
        const file = action ? "act-" + encodeAction(action) : "state-" + ticket;
        return requestFile(file, initialLabels.unavailable);
    }

    const strategies = ["auto", "preferDirect", "directOnly", "preferRelay", "relayOnly"];
    function Panel({ close, react, labels = initialLabels, settingsOnly = false }) {
        const t = react;
        const h = t.createElement;
        const [state, setState] = t.useState(null);
        const [settings, setSettings] = t.useState(settingsOnly);
        const [diagnostics, setDiagnostics] = t.useState(false);
        const [selectedId, setSelectedId] = t.useState("");
        const [address, setAddress] = t.useState("");
        const [automatic, setAutomatic] = t.useState(false);
        const [strategy, setStrategy] = t.useState("auto");
        const [notice, setNotice] = t.useState("");
        const [busy, setBusy] = t.useState(false);
        const [layout, setLayout] = t.useState(savedLayout);
        const [columns, setColumns] = t.useState(gridColumns());
        const pending = t.useRef("");
        const mounted = t.useRef(false);
        const settingsInitialized = t.useRef(false);
        const joiningRoom = t.useRef("");
        const listLayoutFacet = typeof Q === "function" ? Q(layout === "list") : null;

        t.useEffect(() => {
            if (typeof window === "undefined" || typeof window.addEventListener !== "function") return;
            const onResize = () => setColumns(gridColumns());
            onResize();
            window.addEventListener("resize", onResize);
            return () => window.removeEventListener("resize", onResize);
        }, []);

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
                        setStrategy(next.strategy || "auto");
                    }
                    if (pending.current && next.result && next.result.id === pending.current) {
                        pending.current = "";
                        setBusy(false);
                        setNotice(next.result.message);
                        if (next.result.saved) {
                            setAddress(next.address);
                            if (!settingsOnly) setSettings(false);
                        }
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
            if (pending.current && kind !== "cancel_join") return;
            joiningRoom.current = kind === "join" ? args.room : "";
            const id = String(Date.now()) + "-" + (++serial);
            pending.current = id;
            setBusy(true);
            setNotice("");
            try {
                await request(Object.assign({ kind, id }, args));
            } catch (error) {
                if (!mounted.current || pending.current !== id) return;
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
            setStrategy(state.strategy || "auto");
            setNotice("");
            setSettings(true);
        }
        const { page, button, gap, message, field, roster } = controls(h);
        const unconfigured = state && state.status === "unconfigured";
        const showSettings = settings || unconfigured;
        const connectionAction = state && connectionActions[state.status];
        const rooms = state ? state.rooms : [];
        const selected = rooms.find(room => room.roomId === selectedId);
        const online = state && state.status === "online";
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
        function toggleLayout() {
            const next = layout === "list" ? "grid" : "list";
            savedLayout = next;
            try {
                if (typeof localStorage !== "undefined") localStorage.setItem("bedlink.roomLayout", next);
            } catch (_) { }
            setLayout(next);
        }
        function layoutToggle() {
            const isList = layout === "list";
            if (typeof vse === "function" && listLayoutFacet) {
                return h("div", { style: { flexShrink: 0, marginRight: "1rem" } },
                    h(vse, { isListLayout: listLayoutFacet, onClick: toggleLayout }));
            }
            return h("div", { style: { width: "12rem", flexShrink: 0, marginRight: "1rem" } },
                button(isList ? labels.layout_grid : labels.layout_list, toggleLayout, false));
        }
        function roomRow(room) {
            const open = () => openDetails(room.roomId);
            return h("div", { key: room.roomId, onClick: open, style: { ...card, ...row, flexWrap: "wrap",
                borderLeft: "0.4rem solid " + (room.state === "full" ? "#8c8d90" : "#6cc349") } },
                h("div", { style: { ...grow, ...wrap, flexBasis: "28rem", paddingRight: "1.2rem" } },
                    h("div", { style: heading }, room.roomName),
                    h("div", { style: { marginTop: "0.4rem" } }, labels.room_host + "  " + room.hostName
                        + "     " + labels.room_players + "  " + occupancy(room)),
                    h("div", { style: { ...muted, marginTop: "0.4rem" } }, labels.game_version + "  " + (room.mcVersion || "—")
                        + "     " + labels.protocol + "  " + (room.protocolVersion || "—")
                        + "     " + labels.latency + "  " + latency(room)),
                    roster(room)),
                h("div", { style: actionWidth, onClick: e => e.stopPropagation() },
                    roomAction(room), gap(), button(labels.room_details, open, false)));
        }
        function roomCard(room) {
            const open = () => openDetails(room.roomId);
            const width = (100 / columns) + "%";
            return h("div", { key: room.roomId, style: { width, boxSizing: "border-box",
                padding: "0 0.6rem 1.2rem", display: "flex", flexDirection: "column" } },
                h("div", { onClick: open, style: { ...column, flexGrow: 1, backgroundColor: "#313233",
                    padding: "1.2rem", borderTop: "0.4rem solid " + (room.state === "full" ? "#8c8d90" : "#6cc349") } },
                    h("div", { style: { ...column, flexGrow: 1, marginBottom: "1rem" } },
                        h("div", { style: heading }, room.roomName),
                        h("div", { style: { ...row, flexWrap: "wrap", justifyContent: "space-between", marginTop: "0.6rem" } },
                            h("div", { style: { ...wrap, marginRight: "0.8rem" } }, labels.room_host + "  " + room.hostName),
                            h("div", { style: { flexShrink: 0 } }, labels.room_players + "  " + occupancy(room))),
                        h("div", { style: { ...muted, marginTop: "0.5rem" } }, labels.game_version + "  " + (room.mcVersion || "—")
                            + "   ·   " + labels.latency + "  " + latency(room)),
                        h("div", { style: { ...muted, marginTop: "0.3rem" } }, labels.protocol + "  " + (room.protocolVersion || "—")),
                        roster(room)),
                    h("div", { style: { ...row, flexShrink: 0 }, onClick: e => e.stopPropagation() },
                        h("div", { style: { ...grow, marginRight: "0.6rem" } }, roomAction(room)),
                        h("div", { style: grow }, button(labels.room_details, open, false)))));
        }
        function roomList() {
            if (!rooms.length && !online) return null;
            const header = h("div", { style: { ...row, marginBottom: "0.8rem" } },
                layoutToggle(),
                h("div", { style: grow }, labels.public_rooms + " (" + rooms.length + ")"));
            if (rooms.length) return h("div", null,
                header,
                layout === "grid"
                    ? h("div", { style: { display: "flex", flexDirection: "row", flexWrap: "wrap",
                        marginLeft: "-0.6rem", marginRight: "-0.6rem" } }, rooms.map(roomCard))
                    : rooms.map(roomRow));
            return h("div", { style: { ...column, flexGrow: 1 } },
                header,
                h("div", { style: { ...column, flexGrow: 1, alignItems: "center", justifyContent: "center",
                    padding: "1.6rem 0", textAlign: "center" } },
                    // 复用世界页的空列表插画。
                    typeof Pie === "string" ? h("img", { src: Pie, alt: "", style: {
                        width: "22.4rem", height: "9.6rem", imageRendering: "pixelated", marginBottom: "1.2rem" } }) : null,
                    h("div", { style: { fontSize: "2rem" } }, labels.empty),
                    h("div", { style: { ...muted, maxWidth: "46rem", marginTop: "0.6rem" } }, labels.empty_hint)));
        }
        function diagnosticDetails() {
            const info = state.diagnostics;
            return h("div", { style: card },
                field(labels.diag_connection, labels[state.status]),
                field(labels.protocol, info.protocol),
                field(labels.diag_last_error, info.lastError),
                field(labels.diag_reconnect, state.retryMessage || labels.diag_no_reconnect),
                field(labels.diag_room_status, labels[info.roomStatus]),
                field(labels.diag_turn, info.hasTurnConfig ? labels.diag_turn_received : labels.diag_turn_missing));
        }
        function roomDetails(room) {
            if (!room) return online ? message(labels.room_gone, true) : null;
            return h("div", null,
                h("div", { style: { ...card, ...row, flexWrap: "wrap" } },
                    h("div", { style: { ...heading, ...grow, flexBasis: "22rem" } }, room.roomName),
                    h("div", { style: actionWidth }, roomAction(room))),
                h("div", { style: card },
                    field(labels.room_host, room.hostName), field(labels.room_players, occupancy(room)), roster(room)),
                h("div", { style: card },
                    field(labels.world, room.worldName), field(labels.mode, room.gameMode), field(labels.region, room.region),
                    field(labels.game_version, room.mcVersion), field(labels.protocol, room.protocolVersion),
                    field(labels.room_id, room.roomId)),
                h("div", { style: card }, field(labels.latency, latency(room)),
                    field(labels.viewer_rtt, rtt(state.lobbyRttMs)), field(labels.host_rtt, rtt(room.hostLobbyRttMs))));
        }
        function statusBar() {
            const status = state ? state.retryMessage || labels[state.status] : labels.loading;
            const color = online ? "#86d562" : !state || state.status === "offline" ? "#b1b2b5" : "#ffda79";
            const ping = online && Number.isFinite(state.lobbyRttMs) && state.lobbyRttMs >= 0 ? rtt(state.lobbyRttMs) : "";
            const joining = joiningRoom.current || (state && state.joiningRoom);
            const action = !joining && !showSettings && !selectedId && connectionAction;
            return h("div", { style: { ...row, flexWrap: "wrap", marginBottom: "0.8rem" } },
                h("div", { style: { ...row, ...grow, flexBasis: "20rem", padding: "0.8rem 0" } },
                    h("div", { style: { width: "1rem", height: "1rem", backgroundColor: color, marginRight: "0.8rem" } }),
                    h("div", { style: { ...grow, color } }, status + (ping ? "    " + ping : ""))),
                joining ? h("div", { style: { ...actionWidth, marginRight: "0.8rem" } },
                    button(labels.cancel_join, () => act("cancel_join", { room: joining }), busy && !joiningRoom.current)) : null,
                action ? h("div", { style: { ...actionWidth, marginRight: "0.8rem" } },
                    button(labels[action[0]], () => act(action[1]), busy, online ? "secondary" : "primary")) : null,
                !selectedId ? h("div", { style: actionWidth }, button(labels.diagnostics, () => {
                    setNotice(""); setDiagnostics(true);
                }, !state || busy)) : null);
        }
        function settingsForm() {
            return h("div", { style: card },
                h(Og, { label: labels.address, value: address, maxLength: 1024, onChange: setAddress }), gap(),
                h("div", { style: row },
                    h("div", { style: grow }, labels.auto),
                    h("div", { style: { width: "10rem", flexShrink: 0 } },
                        button(automatic ? labels.on : labels.off, () => setAutomatic(!automatic), busy))), gap(),
                h("div", { style: row },
                    h("div", { style: grow }, labels.strategy),
                    h("div", { style: actionWidth }, button(labels["strategy_" + strategy],
                        () => setStrategy(strategies[(strategies.indexOf(strategy) + 1) % strategies.length]), busy))), gap(),
                button(labels.apply, () => act("save", { address, automatic, strategy }), busy, "primary"));
        }

        const view = diagnostics ? "diagnostics" : showSettings ? "settings" : selectedId ? "details" : "rooms";
        const title = diagnostics ? labels.diagnostics : unconfigured ? labels.configure : showSettings ? labels.settings
            : selectedId ? labels.room_details : labels.title;
        return page(view, title, button(labels.back, back, busy),
            view === "rooms" ? button(labels.settings, edit, !state || busy) : null,
            diagnostics ? null : statusBar(),
            message(notice), message(!diagnostics && state && state.error, true),
            diagnostics ? diagnosticDetails() : showSettings ? settingsForm() : selectedId ? roomDetails(selected) : roomList());
    }

    function SettingsCreatePanel({ close, react, labels = initialLabels }) {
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
        const { page, button, gap, message, field, roster } = controls(h);
        return page(activeRoom ? "host" : "create", labels.create_room, button(labels.back, close, busy), null,
            message(notice), message(!notice && state && state.error, true),
            activeRoom ? h("div", null,
                h("div", { style: card },
                    h("div", { style: heading }, room ? room.roomName : name.trim() || labels.room_name), gap(),
                    message(state.publishNotice || labels.room_active),
                    room ? h("div", null, field(labels.room_host, room.hostName),
                        field(labels.room_players, occupancy(room)), roster(room)) : h("div", null, labels.loading),
                    field(labels.room_id, state.room)),
                button(labels.close_room, () => act("leave"), busy || state.pending))
            : h("div", { style: card },
                h(Og, { label: labels.room_name, value: name, maxLength: 48, onChange: setName }), gap(),
                h("div", { style: muted }, status), gap(),
                button(labels.create, () => act("create", name.trim()), busy || !canCreate || !name.trim(), "primary")));
    }

    return {
        useLabels,
        Panel,
        SettingsCreatePanel
    };
})();
