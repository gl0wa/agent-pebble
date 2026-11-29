import type { Env, Notice, Quota, Task } from "../core/protocol.js";

export interface TaskObservation {
  task: Task;
  updated: number;
  expiresAt?: number;
  runId?: string;
  requestId?: string;
  snoozed?: boolean;
  quiet?: boolean;
  child?: boolean;
  backgroundChildren?: string[];
}

export type AdapterEvent =
  | {
    kind: "snapshot";
    envs?: Env[];
    tasks?: TaskObservation[];
    quotas?: Quota[];
    baseline?: boolean;
    resync?: boolean;
  }
  | {
    kind: "patch";
    envs?: Env[];
    tasks?: TaskObservation[];
    remove?: string[];
    quotas?: Quota[];
  }
  | { kind: "notify"; notice: Notice };

export interface OrchestratorAdapter {
  readonly id: string;
  run(emit: (event: AdapterEvent) => void, signal: AbortSignal): Promise<void>;
}
