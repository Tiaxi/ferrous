// SPDX-License-Identifier: GPL-3.0-or-later

//! The preferred output survives unplugging. Only the devices currently
//! offered by the sound server may become a `GStreamer` sink's target.

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AudioDevice {
    pub id: String,
    pub name: String,
}

impl AudioDevice {
    #[must_use]
    pub fn new(id: String, name: String) -> Option<Self> {
        if id.trim().is_empty()
            || id.contains(char::is_control)
            || name.trim().is_empty()
            || name.contains(char::is_control)
            || id.len() > 1024
            || name.len() > 1024
        {
            return None;
        }
        Some(Self { id, name })
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AudioOutput {
    pub device: Option<AudioDevice>,
    pub pause_on_disconnect: bool,
}

impl Default for AudioOutput {
    fn default() -> Self {
        Self {
            device: None,
            pause_on_disconnect: true,
        }
    }
}

#[cfg(feature = "gst")]
pub(super) mod pulse {
    use super::{AudioDevice, AudioOutput};
    use crossbeam_channel::{bounded, Receiver};
    use gst::prelude::*;
    use gstreamer as gst;
    use std::sync::Arc;

    /// Subscribe only to the provider that supplies pulsesink targets.
    /// A general device monitor can also offer the same card through ALSA
    /// and native `PipeWire`, whose identifiers cannot be used by pulsesink.
    pub(crate) struct Monitor {
        provider: gst::DeviceProvider,
        pub changed: Receiver<()>,
    }

    impl Monitor {
        /// Called on the `GStreamer` worker before the first playback command.
        pub fn start() -> Option<Self> {
            let provider = gst::DeviceProviderFactory::by_name("pulsedeviceprovider")?;
            let (tx, changed) = bounded(1);
            let bus = provider.bus();
            bus.set_sync_handler(move |_, _| {
                // The provider owns the latest list. Never call back into
                // it from its notification thread or queue stale lists.
                let _ = tx.try_send(());
                gst::BusSyncReply::Drop
            });
            if provider.start().is_err() {
                bus.unset_sync_handler();
                return None;
            }
            Some(Self { provider, changed })
        }

        pub fn devices(&self) -> Arc<[AudioDevice]> {
            let mut devices: Vec<_> = self
                .provider
                .devices()
                .iter()
                .filter(|device| device.has_classes("Audio/Sink"))
                .filter_map(|device| {
                    device.find_property("internal-name")?;
                    let id = device
                        .property_value("internal-name")
                        .get::<String>()
                        .ok()?;
                    AudioDevice::new(id, device.display_name().to_string())
                })
                .collect();
            devices.sort_by(|a, b| (&a.name, &a.id).cmp(&(&b.name, &b.id)));
            devices.into()
        }
    }

    impl Drop for Monitor {
        fn drop(&mut self) {
            self.provider.bus().unset_sync_handler();
            self.provider.stop();
        }
    }

    #[derive(Default)]
    pub(crate) struct Routing {
        pub preference: AudioOutput,
        pub devices: Arc<[AudioDevice]>,
        pub target: Option<String>,
    }

    impl Routing {
        /// Return whether the pipeline needs a new route and whether the
        /// listener lost the device they were using. Selecting another
        /// device and starting with one absent are never a disconnection.
        pub fn update(
            &mut self,
            preference: AudioOutput,
            devices: Arc<[AudioDevice]>,
        ) -> (bool, bool) {
            let target = preference
                .device
                .as_ref()
                .filter(|wanted| devices.iter().any(|d| d.id == wanted.id))
                .map(|d| d.id.clone());
            let changed = self.target != target;
            let pause = changed
                && target.is_none()
                && preference.pause_on_disconnect
                && preference
                    .device
                    .as_ref()
                    .is_some_and(|d| Some(&d.id) == self.target.as_ref());
            self.preference = preference;
            self.devices = devices;
            self.target = target;
            (changed, pause)
        }
    }
}
