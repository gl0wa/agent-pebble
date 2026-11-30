import { array, record, string } from "../../core/protocol.js";
import type { ModelSelection, RuntimeMode } from "./rpc.js";

export function modelSelection(value: unknown): ModelSelection | undefined {
  const raw = record(value);
  const instanceId = string(raw.instanceId) || string(raw.provider);
  const model = string(raw.model);
  if (instanceId && model) {
    const options = raw.options;
    return { instanceId, model, options: options && typeof options === "object" ? options : undefined };
  }
}

export function runtimeMode(value: unknown): RuntimeMode | undefined {
  if (value === "approval-required" || value === "auto-accept-edits" || value === "auto" || value === "full-access") return value;
}

export interface VoiceDefaults {
  model?: ModelSelection;
  mode?: RuntimeMode;
  overrides: Map<string, { model?: ModelSelection | null; mode?: RuntimeMode }>;
  folded: boolean;
}

export function voiceDefaults(value: unknown): VoiceDefaults {
  const settings = record(value);
  const overrides = new Map(Object.entries(record(settings.projectSettingsOverrides)).map(([id, value]) => {
    const override = record(value);
    return [id, {
      model: override.defaultModelSelection === null ? null : modelSelection(override.defaultModelSelection),
      mode: runtimeMode(override.defaultRuntimeMode),
    }];
  }));
  return {
    model: modelSelection(settings.defaultModelSelection),
    mode: runtimeMode(settings.defaultRuntimeMode),
    overrides, folded: settings.projectSettingsFolded === true,
  };
}

export function providerVoiceDefault(value: unknown): ModelSelection | undefined {
  const raw = record(value);
  const instanceId = string(raw.instanceId);
  if (!instanceId || raw.enabled !== true || raw.installed === false ||
      raw.availability === "unavailable" || raw.status === "error") return;
  const models = array(raw.models).map(record);
  const selected = models.find(({ isDefault, isCustom }) => isDefault === true && isCustom !== true)
    ?? models.find(({ isCustom }) => isCustom !== true) ?? models[0];
  const model = string(selected?.slug);
  if (model) return { instanceId, model };
}
