/* Builders and a fake hub fetch for tests that run the real web app views. */

/** One DevicesWithFeatures entry. `transport` is left out of the device when not given. */
export function makeDevice(id, name, commands, { transport } = {}) {
  return {
    Device: { "Id-": id, Name: name, ...(transport === undefined ? {} : { Transport: transport }) },
    Commands: commands.map((command) => ({ Name: command, "FunctionId-": 0 })),
  };
}

/** One activity. `extra` adds fields such as IsTuningDefault. */
export function makeActivity(id, name, order, roles, extra = {}) {
  return {
    "Id-": id, Name: name, ActivityDisplayName: name, ActivityOrder: order, Type: 1, ActivityGroup: 1,
    ...extra,
    Roles: roles, EnterActions: [], LeaveActions: [],
  };
}

/** A hub config: one ActivityFunctionMap per activity. `ok` is left out when not given. */
export function makeConfigSnapshot({ ok, revision, activities, maps, devices }) {
  return {
    ...(ok === undefined ? {} : { ok }),
    revision,
    activityList: { Activities: activities },
    mapList: { ButtonMaps: maps },
    functionList: {
      FunctionMaps: activities.map((a) => ({
        __type: "ActivityFunctionMap", "ActivityId-": a["Id-"], UIModeName: `Functions.UserConfigurator.${a["Id-"]}`, FunctionGroups: [],
      })),
    },
    deviceList: { DevicesWithFeatures: devices },
  };
}

/* Replaces globalThis.fetch with a hub that serves `seed` and keeps what
   /api/activity-save receives. The caller restores fetch (dom-shim's
   install().restore() does). `hub` is the state module: when given, its
   config is set to the seed. `routes(url, init, reply)` answers other paths. */
export function withMockedSim(seed, { hub, remotes = [{ equadId: "16414" }], routes } = {}) {
  let server = structuredClone(seed);
  const saves = [];
  globalThis.fetch = async (url, init = {}) => {
    const u = new URL(String(url), "http://hub.local");
    const reply = (status, body) => ({
      ok: status >= 200 && status < 300, status,
      text: async () => JSON.stringify(body), json: async () => body,
    });
    if (u.pathname === "/api/activity-config") return reply(200, { ...server, ok: true });
    if (u.pathname === "/api/remotes") return reply(200, { ok: true, remotes });
    if (u.pathname === "/api/activity-save") {
      const body = JSON.parse(init.body);
      saves.push(body);
      server = { ...server, activityList: body.activityList, mapList: body.mapList, functionList: body.functionList, revision: `rev${saves.length + 1}` };
      return reply(200, { ok: true, revision: server.revision });
    }
    return (routes && await routes(u, init, reply)) || reply(404, { ok: false });
  };
  if (hub) {
    hub.state.config = structuredClone(server);
    hub.state.configLoaded = true;
    hub.state.configError = null;
  }
  return { getServer: () => server, saves };
}
