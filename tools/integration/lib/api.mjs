// Requests use the page's browser, so they work after mini.leave().
export async function apiAccess(mini) {
  const found = await mini.rpc('getApiAccess');
  if (!found.enabled) await mini.rpc('setApiAccessEnabled', { enabled: true });
  // The global switch masks the saved MCP preference when it is off.
  const { mcpEnabled } = found.enabled ? found : await mini.rpc('getApiAccess');
  if (mcpEnabled === false) await mini.rpc('setMcpEnabled', { enabled: true });
  const origin = new URL(mini.url).origin;
  const created = new Set();
  let calls = 0;

  const request = async (pathname, secret, { method = 'POST', body } = {}) => {
    const response = await mini.page.request.fetch(origin + pathname, {
      method,
      headers: secret === null ? {} : { Authorization: `Bearer ${secret}` },
      ...(body === undefined ? {} : { data: JSON.stringify(body) }),
      maxRetries: 2,
      timeout: 30_000,
    });
    const type = response.headers()['content-type'] ?? '';
    const bytes = await response.body();
    return { status: response.status(), type, bytes, json: type.startsWith('application/json') && bytes.length ? JSON.parse(bytes.toString()) : null };
  };
  const call = (pathname, secret, name, params) =>
    request(pathname, secret, { body: { jsonrpc: '2.0', id: ++calls, method: name, ...(params === undefined ? {} : { params }) } });

  const token = async (role, name = `integration-${role}-${Date.now().toString(36)}`, client = 'api') => {
    const { id, token: secret } = await mini.rpc('createApiToken', { name, role, client });
    created.add(id);
    return {
      id,
      name,
      secret,
      rpc: (method, params) => call('/api/rpc', secret, method, params),
      mcp: (method, params) => call('/api/mcp', secret, method, params),
      tool: async (tool, args = {}) => (await call('/api/mcp', secret, 'tools/call', { name: tool, arguments: args })).json?.result,
      screenshot: (query = '') => request(`/api/screenshot${query}`, secret, { method: 'GET' }),
      revoke: async () => {
        await mini.rpc('revokeApiToken', { id });
        created.delete(id);
      },
    };
  };
  const restore = async () => {
    try {
      for (const id of created) await mini.rpc('revokeApiToken', { id });
      created.clear();
      if (typeof mcpEnabled === 'boolean' && (await mini.rpc('getApiAccess')).mcpEnabled !== mcpEnabled) {
        await mini.rpc('setMcpEnabled', { enabled: mcpEnabled });
      }
    } finally {
      if (!found.enabled) await mini.rpc('setApiAccessEnabled', { enabled: false });
    }
  };
  return { token, restore, anonymous: (method, params) => call('/api/rpc', null, method, params), call };
}

export function jpegSize(bytes) {
  if (bytes[0] !== 0xff || bytes[1] !== 0xd8) throw new Error('not a JPEG: no SOI marker');
  for (let at = 2; at + 9 < bytes.length;) {
    if (bytes[at] !== 0xff) throw new Error(`not a JPEG: no marker at byte ${at}`);
    const marker = bytes[at + 1];
    if (marker === 0xc0) return { height: bytes.readUInt16BE(at + 5), width: bytes.readUInt16BE(at + 7) };
    at += 2 + bytes.readUInt16BE(at + 2);
  }
  throw new Error('not a baseline JPEG: no SOF0 segment');
}
