// The gateway, as the page uses it: the same REST and WebSocket interface
// that the test scenarios use, on the address the page itself came from.

import {
  type FaultMode,
  type Foam,
  type FaultStatus,
  type PanelChoice,
  type Sample,
  type Setpoints,
  type State,
  parseFault,
  parsePanelChoice,
  parseSample,
  parseSetpoints,
  parseState,
} from "./model.js";

/** An answer of the gateway that is not a success, in its own words. */
export class ApiError extends Error {
  constructor(
    message: string,
    readonly status: number,
  ) {
    super(message);
  }
}

async function request(method: "GET" | "PUT", path: string, body?: unknown): Promise<unknown> {
  const response = await fetch(path, {
    method,
    cache: "no-store",
    ...(body === undefined ? {} : { body: JSON.stringify(body), headers: { "Content-Type": "application/json" } }),
  });
  const answer: unknown = await response.json().catch(() => null);
  if (!response.ok) {
    const said =
      typeof answer === "object" && answer !== null ? (answer as Record<string, unknown>)["error"] : undefined;
    throw new ApiError(typeof said === "string" ? said : `the gateway answered ${response.status}`, response.status);
  }
  return answer;
}

export async function getState(): Promise<State> {
  return parseState(await request("GET", "/api/state"));
}

/** The newest `limit` samples, keeping each `every`-th, oldest first. */
export async function getHistory(limit: number, every: number): Promise<Sample[]> {
  const answer = await request("GET", `/api/history?limit=${limit}&every=${every}`);
  if (!Array.isArray(answer)) {
    throw new Error("the history is not a list");
  }
  return answer.map(parseSample);
}

/** The fault on the controller's link, or null if the gateway has no proxy. */
export async function getFault(): Promise<FaultStatus | null> {
  try {
    return parseFault(await request("GET", "/api/fault"));
  } catch (error) {
    if (error instanceof ApiError && error.status === 404) {
      return null;
    }
    throw error;
  }
}

export async function putFault(mode: FaultMode, delayMs: number): Promise<FaultStatus> {
  return parseFault(await request("PUT", "/api/fault", mode === "delay" ? { mode, delay_ms: delayMs } : { mode }));
}

/** Writes a recipe. The answer is what the plant now holds. */
export async function putSetpoints(setpoints: Setpoints): Promise<Setpoints> {
  return parseSetpoints(await request("PUT", "/api/setpoints", setpoints));
}

/** Chooses the foam that is laid from now on. */
export async function putFoam(foam: Foam): Promise<void> {
  await request("PUT", "/api/foam", { foam });
}

/** Sets what the saw cuts. The answer is what the plant now holds. */
export async function putPanel(panel: PanelChoice): Promise<PanelChoice> {
  return parsePanelChoice(await request("PUT", "/api/panel", panel));
}

const RETRY_MS = 1000;

/**
 * Keeps a WebSocket to the gateway open and hands over every sample. When
 * the connection is lost it is opened again, once a second, for as long as
 * the page lives.
 */
export function stream(onSample: (sample: Sample) => void, onLink: (open: boolean) => void): void {
  const scheme = location.protocol === "https:" ? "wss:" : "ws:";
  const connect = (): void => {
    const socket = new WebSocket(`${scheme}//${location.host}/api/ws`);
    socket.addEventListener("open", () => onLink(true));
    socket.addEventListener("message", (event: MessageEvent<unknown>) => {
      if (typeof event.data !== "string") {
        return;
      }
      try {
        onSample(parseSample(JSON.parse(event.data)));
      } catch (error) {
        // A gateway that speaks differently: say so once per message and go
        // on, the next one may be fine.
        console.error("sample not understood:", error);
      }
    });
    socket.addEventListener("close", () => {
      onLink(false);
      setTimeout(connect, RETRY_MS);
    });
  };
  connect();
}
