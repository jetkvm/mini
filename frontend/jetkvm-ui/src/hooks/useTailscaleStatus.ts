import { useCallback, useEffect, useRef, useState } from "react";

import { useCapability, type TailscaleStatus } from "@hooks/stores";
import { type JsonRpcRequest, useJsonRpc } from "@hooks/useJsonRpc";

export function useTailscaleStatus() {
  const supported = useCapability("tailscale");
  const [status, setStatus] = useState<TailscaleStatus | null>(null);
  const events = useRef(0);

  const onEvent = useCallback((payload: JsonRpcRequest) => {
    if (payload.method !== "tailscaleStatus") return;
    events.current++;
    setStatus(payload.params as TailscaleStatus);
  }, []);
  const { send } = useJsonRpc(onEvent);

  const refresh = useCallback(() => {
    if (!supported) return;
    const before = events.current;
    void send("getTailscaleStatus", {}, resp => {
      if ("error" in resp || events.current !== before) return;
      setStatus(resp.result as TailscaleStatus);
    });
  }, [send, supported]);

  useEffect(refresh, [refresh]);

  return { status, refresh, send };
}
