const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const [mode, dir] = process.argv.slice(2);
const read = file => fs.readFileSync(file, 'utf8').replace(/^\uFEFF/, '');
const generated = name => path.join(dir, name + '.js');

// Inspect the original bundle before injection, so our own references cannot satisfy the checks.
function checkBundle() {
    const source = read(dir);
    const signatures = [
        ['Cg button', /\bCg=\w+=>\{let\{([^}]+)\}/, ['children', 'disabled', 'variant']],
        ['Og text input', /function Og\(\{([^}]+)\}\)/, ['value', 'maxLength', 'onChange', 'label']],
        ['Ud spacing', /function Ud\(\{(size):\w+\}\)\{return \w+\.createElement\("div"/, []],
        ['vse layout button', /function vse\(\{([^}]+)\}\)/, ['isListLayout', 'onClick']],
        ['Q facet', /function Q\(\w+\)\{return\(0,\w+\.useMemo\)\(\(\)=>\w+\(\w+\)\?\w+:\w+\(\w+\)/, []],
        ['k derived facet', /function k\(\w+,\w+,\w+,\w+=\w+\)\{const \w+=\(0,\w+\.useCallback\)\([^)]*\);return\(0,\w+\.useMemo\)/, []]
    ];
    const missing = [];
    for (const [name, pattern, props] of signatures) {
        const match = pattern.exec(source);
        if (!match) { missing.push(name); continue; }
        const keys = match[1]?.split(',').map(pair => pair.split(':')[0]);
        for (const key of props) if (!keys.includes(key)) missing.push(name + '.' + key);
    }
    assert.equal(missing.length, 0, 'Review changed OreUI bindings: ' + missing.join(', '));
    console.log('Client component signatures passed: Cg, Og, Ud, Q, k');
}

const marker = '__BEDLINK_OPTIONS__';
function checkPage() {
    const source = read('src/ui/LobbyPage.js');
    assert.equal(source.split(marker).length, 2, 'Expected one options marker');
    const page = vm.runInNewContext(source + '\n;bedlinkPage', {
        __BEDLINK_OPTIONS__: {path: '', language: 'zh_CN', labels: {}}
    }, {filename: 'src/ui/LobbyPage.js', timeout: 2000});
    for (const name of ['useLabels', 'Panel', 'SettingsCreatePanel']) {
        assert.equal(typeof page[name], 'function', 'Expected bedlinkPage.' + name + ' to be a function');
    }
    console.log('OreUI LobbyPage.js syntax and exports passed');
    return source;
}

function prepare() {
    const source = checkPage();
    const loader = read('src/ui/LobbyPage.cpp');
    const labels = {};
    const languages = ['zh_CN', 'en_US', 'zh_TW'].map(locale => JSON.parse(read('lang/' + locale + '.json')));
    // Mirror the two label lists in loadScript, not all available translation keys.
    for (const [, keys, prefix] of loader.matchAll(/for\s*\(auto key\s*:\s*\{([^}]+)\}\)\s*\{?\s*labels\[key\]\s*=\s*tr\(std::string\("(\w+)\."\)/g)) {
        for (const [, key] of keys.matchAll(/"(\w+)"/g)) {
            const id = prefix + '.' + key;
            for (const lang of languages) assert.ok(lang[id], 'Missing translation: ' + id);
            labels[key] = languages[0][id];
        }
    }
    for (const [, key] of source.matchAll(/\blabels\.(\w+)/g)) {
        assert.ok(labels[key], 'Label not exported by loadScript: ' + key);
    }
    const strategyList = source.match(/\bconst strategies\s*=\s*\[([^\]]+)\]/);
    assert.ok(strategyList, 'Missing strategies list');
    for (const [, name] of strategyList[1].matchAll(/"(\w+)"/g)) {
        assert.ok(labels['strategy_' + name], 'Strategy label not exported by loadScript: strategy_' + name);
    }
    const options = JSON.stringify({path: '/hbui/bedlink-test/', labels});
    fs.writeFileSync(generated('page-script'), source.replace(marker, () => options));
}

// Only model the React hooks and Facet values used by the injected components.
function harness(file) {
    let slots = [], index = 0, context, state, action;
    const api = {}, effects = [], timers = new Set();
    const hookCounts = new Map();
    const t = {
        createElement(type, props, ...children) {
            assert.ok(type, 'Invalid element type');
            if (type === 'Cg') {
                assert.ok(children[0], 'Unlabelled button');
                assert.equal(typeof props.onClick, 'function');
            }
            if (type === 'Og') assert.equal(typeof props.onChange, 'function');
            return {type, props: props || {}, children: children.flat(Infinity)};
        },
        createContext: () => ({Provider: 'context'}), useContext: () => context,
        useState(value) {
            const i = index++;
            if (!(i in slots)) slots[i] = value;
            return [slots[i], next => { slots[i] = typeof next === 'function' ? next(slots[i]) : next; }];
        },
        useRef(value) { return slots[index++] ??= {current: value}; },
        useEffect(fn, deps) {
            const i = index++, last = slots[i];
            if (!last || deps.some((v, n) => v !== last.deps[n])) {
                effects.push(() => { last?.cleanup?.(); slots[i] = {deps, cleanup: fn()}; });
            }
        }
    };
    class Request {
        open(method, url) {
            assert.equal(method, 'GET');
            this.route = url.match(/^\/hbui\/bedlink-test\/(state-|act-)([\da-fA-F-]*)\.\d+-\d+\.json$/);
            assert.ok(this.route, url);
        }
        send() {
            const [, kind, data] = this.route;
            if (kind === 'act-') action = JSON.parse(Buffer.from(data, 'hex').toString());
            this.responseText = JSON.stringify(kind === 'act-' ? {} : {...state,
                result: action && data === action.id ? {id: data, saved: action.kind === 'save', message: ''} : null});
            this.onload();
        }
    }
    const globals = {api, t, console: {error: assert.fail}, XMLHttpRequest: Request,
        setTimeout(fn) { timers.add(fn); return fn; }, clearTimeout: fn => timers.delete(fn),
        Q: value => ({value}), k: (f, deps, inputs) => ({value: f(...inputs.map(x => x.value))}),
        onNativeSelect: v => { api.selected = v; }, AR: {Column:'column'}, Dce: {Provider:'worlds'},
        XJ: {ListItem:'row', ItemMain:'main', ItemCell:'cell'}, az: {Component:'loading'}};
    for (const id of 'Cg Og Ud re spe Qd Hce cpe aQ mpe Bge Sge'.split(' ')) globals[id] = id;
    vm.runInNewContext(read(generated(file)), globals, {filename: file + '.js', timeout: 2000});
    return {
        api, set context(value) { context = value; }, get action() { return action; },
        render(fn, props) {
            index = 0;
            const tree = fn(props);
            if (hookCounts.has(fn)) assert.equal(index, hookCounts.get(fn), 'Hook count changed: ' + fn.name);
            hookCounts.set(fn, index);
            for (const effect of effects.splice(0)) effect();
            return tree;
        },
        reset(next) {
            for (const slot of slots) slot?.cleanup?.();
            assert.equal(timers.size, 0, 'Polling survived page close');
            slots = []; state = next; action = undefined;
        },
        async poll(next) {
            state = next;
            assert.equal(timers.size, 1, 'Expected one pending poll');
            const [fn] = timers;
            timers.delete(fn);
            await fn();
        }
    };
}

function find(tree, type, text) {
    const queue = [tree].flat();
    for (const node of queue) {
        if (!node?.children) continue;
        if (node.type === type && (!text || node.children.includes(text))) return node;
        queue.push(...node.children);
    }
    assert.fail('Missing ' + type + ': ' + (text || ''));
}
const room = {roomId:'123', roomName:'Test', hostName:'Host', playerNames:['Host'], currentPlayers:1, maxPlayers:2};
const online = {status:'online', rooms:[room], canCreate:true, createBlockedReason:'', address:'ws://localhost/ws', autoConnect:true};
async function check(file) {
    const h = harness(file), {api} = h;
    const l = JSON.parse(read('lang/zh_CN.json'));
    const mount = async (element, state) => {
        h.reset(state);
        const draw = () => h.render(element.type, element.props);
        draw(); // First render before the native state response.
        await new Promise(resolve => setImmediate(resolve));
        return draw;
    };
    if (file !== 'settings-page') {
        const entry = h.render(api.worlds).props.value[0];
        assert.ok(entry.text);
        entry.onClick();
        const page = h.render(api.worlds);
        const draw = await mount(page, {...online, status:'unconfigured'});
        const button = key => find(draw(), 'Cg', l['page.' + key]);
        find(draw(), 'Og').props.onChange('ws://localhost/ws');
        await find(draw(), 'Cg', l['settings.apply']).props.onClick();
        assert.equal(h.action?.kind, 'save');
        for (const status of ['offline','connecting','retrying','online']) {
            await h.poll({...online, status, retryMessage:status === 'retrying' ? 'Retry' : ''});
            button({offline:'connect', connecting:'cancel_connect', retrying:'retry_now', online:'disconnect'}[status]);
        }
        button('layout_grid').props.onClick();
        button('layout_list').props.onClick();
        button('layout_grid');
        button('room_details').props.onClick();
        await button('join').props.onClick();
        assert.equal(h.action?.kind, 'join');
        assert.equal(h.action.room, room.roomId);
        await h.poll({...online, rooms:[]});
        button('back').props.onClick();
        await h.poll({...online, rooms:[{...room, state:'full'}]});
        assert.equal(button('full').props.disabled, true);
        h.reset();
    }
    if (file !== 'world-page') {
        const native = h.render(api.settings);
        find(native, 'Sge');
        h.context = find(native, 'context').props.value;
        const rows = value => h.render(api.row, {item:{value:value === null ? null : {value}}, selectedTabFacet:{value:'multiplayer'}});
        assert.equal(rows(null)[1].props.when.value, false);
        assert.equal(rows(42)[1].props.when.value, false);
        const [original, added] = rows('Multiplayer-JSONUI');
        assert.equal(added.props.when.value, true);
        find(added, 'row').props.onSelect();
        const page = find(h.render(api.settings), 'Bge').children[0];
        original.props.onSelect('video');
        assert.equal(api.selected, 'video');
        find(h.render(api.settings), 'Sge');
        const draw = await mount(page, online);
        const click = key => {
            const button = find(draw(), 'Cg', l['page.' + key]);
            assert.equal(button.props.disabled, false, key + ' disabled');
            return button.props.onClick();
        };
        find(draw(), 'Og').props.onChange(' Test ');
        await click('create');
        assert.equal(h.action?.kind, 'create');
        assert.equal(h.action.room, 'Test');
        await h.poll({...online, host:true, room:room.roomId});
        await click('close_room');
        assert.equal(h.action?.kind, 'leave');
        h.reset();
    }
    console.log(file + ': runtime passed');
}
async function main() {
    if (mode === 'page') return checkPage();
    if (mode === 'bundle') return checkBundle();
    if (mode === 'prepare') return prepare();
    for (const file of ['both-pages','world-page','settings-page','renamed-pages']) await check(file);
}
main().catch(error => { console.error(error); process.exitCode = 1; });
