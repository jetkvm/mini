import { useCallback, useEffect, useRef, useState } from "react";
import { useLocation, useSearchParams } from "react-router";

import { sleep } from "@/utils";
import {
  checkUpdateComponents,
  getUpdateStatus,
  type SystemVersionInfo,
  type UpdateComponents,
} from "@/utils/jsonrpc";
import type { UpdatePart } from "@components/UpdatingStatusCard";
import { type OtaState, useDeviceStore, useRTCStore, useUpdateStore } from "@hooks/stores";
import { useJsonRpc } from "@hooks/useJsonRpc";
import { m } from "@localizations/messages.js";

export type UpdateView =
  | "idle"
  | "checking"
  | "upToDate"
  | "available"
  | "updating"
  | "updated"
  | "failed";
type Part = "system" | "app";

const WEIGHTS: Record<Part, [number, number, number]> = {
  app: [0.55, 0.54, 0.01],
  system: [0.1, 0.1, 0.8],
};

function partProgress(otaState: OtaState, part: Part): UpdatePart {
  const [download, verification, install] = WEIGHTS[part];
  const progress = Math.round(
    Math.min(
      (otaState[`${part}DownloadProgress`] || 0) * 100 * download +
        (otaState[`${part}VerificationProgress`] || 0) * 100 * verification +
        (otaState[`${part}UpdateProgress`] || 0) * 100 * install,
      100,
    ),
  );
  const update_type =
    part === "system" ? m.general_update_system_type() : m.general_update_application_type();
  let status = m.general_update_status_awaiting_reboot();
  if (!otaState.metadataFetchedAt) status = m.general_update_status_fetching();
  else if (!otaState[`${part}DownloadFinishedAt`])
    status = m.general_update_status_downloading({ update_type });
  else if (!otaState[`${part}VerifiedAt`])
    status = m.general_update_status_verifying({ update_type });
  else if (!otaState[`${part}UpdatedAt`])
    status = m.general_update_status_installing({ update_type });

  return {
    pending: otaState[`${part}UpdatePending`],
    status,
    progress,
    complete: Boolean(otaState[`${part}UpdatedAt`]),
  };
}

function errorReason(error: unknown): string {
  if (error && typeof error === "object") {
    const { data, message } = error as { data?: unknown; message?: unknown };
    if (typeof data === "string" && data) return data;
    if (typeof message === "string" && message) return message;
  }
  return m.unknown_error();
}

export function useDeviceUpdate(checkOnOpen: boolean, preRelease?: boolean) {
  const { send } = useJsonRpc();
  const channel = useRTCStore(state => state.rpcDataChannel);
  const location = useLocation();
  const [searchParams] = useSearchParams();
  const otaState = useUpdateStore(state => state.otaState);
  const setUpdateAvailable = useUpdateStore(state => state.setUpdateAvailable);
  const { appVersion, systemVersion, setAppVersion, setSystemVersion } = useDeviceStore();

  const customApp = searchParams.get("custom_app_version") || undefined;
  const customSystem = searchParams.get("custom_system_version") || undefined;
  const resetConfig = searchParams.get("reset_config") === "true";
  const custom = customApp !== undefined || customSystem !== undefined;
  const updated = Boolean((location.state as { updateSuccess?: boolean } | null)?.updateSuccess);

  const [view, setView] = useState<UpdateView>(() => {
    if (otaState.updating) return "updating";
    if (otaState.error) return "failed";
    return updated ? "updated" : "idle";
  });
  const [info, setInfo] = useState<SystemVersionInfo | null>(null);
  const [checkError, setCheckError] = useState<string | null>(null);
  const [startError, setStartError] = useState<string | null>(null);
  const attempt = useRef(0);
  const pendingStart = useRef<number | null>(null);
  const initialView = useRef(view);

  const check = useCallback(() => {
    const id = ++attempt.current;
    setCheckError(null);
    setStartError(null);
    setView("checking");
    const components: UpdateComponents = {};
    if (customApp) components.app = customApp;
    if (customSystem) components.system = customSystem;
    const request = custom ? checkUpdateComponents({ components }, false) : getUpdateStatus();
    Promise.all([request, sleep(400)])
      .then(([result]) => {
        if (attempt.current !== id) return;
        setAppVersion(result.local.appVersion ?? "");
        setSystemVersion(result.local.systemVersion);
        setInfo(result);
        if (!custom) setUpdateAvailable(result.systemUpdateAvailable || result.appUpdateAvailable);
        setView(
          custom || result.systemUpdateAvailable || result.appUpdateAvailable
            ? "available"
            : "upToDate",
        );
      })
      .catch((error: unknown) => {
        if (attempt.current !== id) return;
        setCheckError(errorReason(error));
        setView("failed");
      });
  }, [custom, customApp, customSystem, setAppVersion, setSystemVersion, setUpdateAvailable]);

  useEffect(() => {
    if (checkOnOpen && initialView.current === "idle") check();
  }, [checkOnOpen, check]);

  useEffect(() => {
    const attempts = attempt;
    return () => {
      attempts.current++;
    };
  }, []);

  const checkedChannel = useRef(preRelease);
  useEffect(() => {
    const previous = checkedChannel.current;
    checkedChannel.current = preRelease;
    // The initial read describes the channel the firmware already used.
    // A pinned version ignores channel changes altogether.
    if (custom || previous === undefined || previous === preRelease) return;
    if (view === "available" || view === "upToDate") check();
  }, [preRelease, view, check, custom]);

  useEffect(() => {
    if (!otaState.updating && !otaState.error) return;
    attempt.current++;
    setStartError(null);
    setView(otaState.updating ? "updating" : "failed");
  }, [otaState.updating, otaState.error]);

  const failStart = useCallback((id: number, message: string) => {
    if (attempt.current !== id) return;
    attempt.current++;
    setStartError(message);
    setView("failed");
  }, []);

  useEffect(() => {
    const id = pendingStart.current;
    if (view !== "updating" || id === null || id !== attempt.current) return;
    const disconnected = () => failStart(id, m.access_adopt_connection_lost());
    if (channel?.readyState !== "open") {
      disconnected();
      return;
    }
    // Mini emits otaState before fetching metadata, even on a slow update server.
    const timer = window.setTimeout(disconnected, 10000);
    channel.addEventListener("close", disconnected);
    return () => {
      window.clearTimeout(timer);
      channel.removeEventListener("close", disconnected);
    };
  }, [channel, view, otaState.updating, failStart]);

  const start = () => {
    const id = ++attempt.current;
    pendingStart.current = id;
    setStartError(null);
    setView("updating");
    const components: UpdateComponents = {};
    if (customApp !== undefined) components.app = info?.remote?.appVersion;
    if (customSystem !== undefined) components.system = info?.remote?.systemVersion;
    void send(
      custom ? "tryUpdateComponents" : "tryUpdate",
      custom ? { params: { components }, includePreRelease: false, resetConfig } : {},
      resp => {
        if ("error" in resp) failStart(id, errorReason(resp.error));
      },
    ).then(sent => {
      if (!sent) failStart(id, m.access_adopt_connection_lost());
    });
  };

  const offered = view === "available" ? info : null;
  const nextApp =
    offered && (offered.appUpdateAvailable || customApp !== undefined)
      ? offered.remote?.appVersion
      : undefined;
  const nextSystem =
    offered && (offered.systemUpdateAvailable || customSystem !== undefined)
      ? offered.remote?.systemVersion
      : undefined;
  const parts = [
    {
      label: m.general_update_system_update_title(),
      id: "system",
      part: partProgress(otaState, "system"),
    },
    { label: m.general_update_app_update_title(), id: "app", part: partProgress(otaState, "app") },
  ].filter(({ part }) => part.pending);
  const rebooting = parts.length > 0 && parts.every(({ part }) => part.complete);

  return {
    view,
    check,
    start,
    checkError,
    startError,
    otaState,
    appVersion,
    systemVersion,
    nextApp,
    nextSystem,
    offered,
    parts,
    rebooting,
  };
}
