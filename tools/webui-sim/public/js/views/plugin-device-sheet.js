/* Add one manifest-described plugin device from the main Add a device sheet. */
import * as api from "../api.js";
import * as hub from "../state.js";
import { openSheet, snackbar } from "../ui/shell.js";
import { pluginForm } from "./plugin-form.js";

export function openPluginDeviceSheet({ manifest, type, onDone }) {
  return openSheet({
    label: `Add ${type.label}`,
    render: (content, close) => {
      const form = pluginForm(type, null, async (values) => {
        await api.savePluginDevice({ pluginId: manifest.id, ...values });
        await hub.refreshConfig();
        close();
        snackbar(`${type.label} added.`);
        onDone?.();
      }, close, manifest);
      form.classList.add("m-form");
      content.replaceChildren(form);
      form.querySelector("input")?.focus();
    },
  });
}
