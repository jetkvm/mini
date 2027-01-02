import { useCallback, useEffect, useRef, useState } from "react";

import { useRTCStore, type VncState } from "@hooks/stores";
import { type JsonRpcRequest, useJsonRpc } from "@hooks/useJsonRpc";

const POLL_MS = 3000;

export function useVncState() {
  const channel = useRTCStore(store => store.rpcDataChannel);
  const [state, setState] = useState<VncState | null>(null);
  const [unavailable, setUnavailable] = useState(false);
  const revision = useRef(0);

  const onEvent = useCallback((payload: JsonRpcRequest) => {
    if (payload.method !== "vncState") return;
    revision.current++;
    setUnavailable(false);
    setState(payload.params as VncState);
  }, []);
  const { send, request } = useJsonRpc(onEvent);

  const refresh = useCallback(async () => {
    const current = ++revision.current;
    const resp = await request("getVNCState", {});
    if (revision.current !== current || typeof resp === "string") return;
    if ("error" in resp) {
      if (resp.error.code === -32601) {
        setUnavailable(true);
        setState(null);
      }
      return;
    }
    setUnavailable(false);
    setState(resp.result as VncState);
  }, [request]);

  const apply = useCallback((next: VncState) => {
    revision.current++;
    setState(next);
  }, []);

  useEffect(() => {
    // Settings stays mounted across disconnects. Wait for a snapshot from this channel.
    setState(null);
    setUnavailable(false);
  }, [channel]);

  useEffect(() => {
    void refresh();
  }, [refresh]);

  const polls = state ? state.enabled : !unavailable;
  useEffect(() => {
    if (!polls) return;
    let timer: ReturnType<typeof setTimeout> | undefined;
    let stopped = false;
    const wait = () => {
      timer = setTimeout(async () => {
        await refresh();
        if (!stopped) wait();
      }, POLL_MS);
    };
    wait();
    return () => {
      stopped = true;
      clearTimeout(timer);
    };
  }, [polls, refresh]);

  return { state, unavailable, refresh, apply, send };
}
