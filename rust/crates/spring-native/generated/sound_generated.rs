impl<'a> Sound<'a> {
    pub fn play_sound_file(&self, sound_file: &str, volume: f32, pos: sys::Float3, velocity: sys::Float3, channel: i32) -> Result<bool, Error> {
        unsafe {
            let sound_file_cstr = std::ffi::CString::new(sound_file).map_err(|_| Error::invalid_argument("sound_file"))?;
            let query = sys::PlaySoundFileQuery {
                soundFile: sound_file_cstr.as_ptr(),
                volume,
                pos,
                velocity,
                channel,
            };
            let mut result = MaybeUninit::<sys::PlaySoundFileResult>::zeroed();
            let func = self.api.PlaySoundFile.expect("PlaySoundFile function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.success
            })
        }
    }

    pub fn load_sound_def(&self, sound_name: &str) -> Result<bool, Error> {
        unsafe {
            let sound_name_cstr = std::ffi::CString::new(sound_name).map_err(|_| Error::invalid_argument("sound_name"))?;
            let query = sys::LoadSoundDefQuery {
                soundName: sound_name_cstr.as_ptr(),
            };
            let mut result = MaybeUninit::<sys::LoadSoundDefResult>::zeroed();
            let func = self.api.LoadSoundDef.expect("LoadSoundDef function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.success
            })
        }
    }

    pub fn play_sound_stream(&self, ogg_file: &str, volume: f32, enqueue: bool) -> Result<bool, Error> {
        unsafe {
            let ogg_file_cstr = std::ffi::CString::new(ogg_file).map_err(|_| Error::invalid_argument("ogg_file"))?;
            let query = sys::PlaySoundStreamQuery {
                oggFile: ogg_file_cstr.as_ptr(),
                volume,
                enqueue,
            };
            let mut result = MaybeUninit::<sys::PlaySoundStreamResult>::zeroed();
            let func = self.api.PlaySoundStream.expect("PlaySoundStream function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.success
            })
        }
    }

    pub fn stop_sound_stream(&self) -> Result<bool, Error> {
        unsafe {
            let query = sys::StopSoundStreamQuery {
                _unused: 0,
            };
            let mut result = MaybeUninit::<sys::StopSoundStreamResult>::zeroed();
            let func = self.api.StopSoundStream.expect("StopSoundStream function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.success
            })
        }
    }

    pub fn pause_sound_stream(&self) -> Result<bool, Error> {
        unsafe {
            let query = sys::PauseSoundStreamQuery {
                _unused: 0,
            };
            let mut result = MaybeUninit::<sys::PauseSoundStreamResult>::zeroed();
            let func = self.api.PauseSoundStream.expect("PauseSoundStream function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.success
            })
        }
    }

    pub fn set_sound_stream_volume(&self, volume: f32) -> Result<bool, Error> {
        unsafe {
            let query = sys::SetSoundStreamVolumeQuery {
                volume,
            };
            let mut result = MaybeUninit::<sys::SetSoundStreamVolumeResult>::zeroed();
            let func = self.api.SetSoundStreamVolume.expect("SetSoundStreamVolume function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.success
            })
        }
    }

    pub fn get_sound_stream_time(&self) -> Result<f32, Error> {
        unsafe {
            let query = sys::GetSoundStreamTimeQuery {
                _unused: 0,
            };
            let mut result = MaybeUninit::<sys::GetSoundStreamTimeResult>::zeroed();
            let func = self.api.GetSoundStreamTime.expect("GetSoundStreamTime function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.time
            })
        }
    }

    pub fn get_sound_devices(&self) -> Result<Vec<String>, Error> {
        unsafe {
            let query = sys::GetSoundDevicesQuery {
                _unused: 0,
            };
            let mut result = MaybeUninit::<sys::GetSoundDevicesResult>::zeroed();
            let func = self.api.GetSoundDevices.expect("GetSoundDevices function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                {
                    if result.count == 0 || result.devices.is_null() {
                        Vec::new()
                    } else {
                        let slice = slice::from_raw_parts(result.devices, result.count as usize);
                        slice.iter().map(|&ptr| {
                            if ptr.is_null() {
                                String::new()
                            } else {
                                CStr::from_ptr(ptr).to_string_lossy().into_owned()
                            }
                        }).collect()
                    }
                }
            })
        }
    }

    pub fn get_sound_effect_params(&self) -> Result<bool, Error> {
        unsafe {
            let query = sys::GetSoundEffectParamsQuery {
                _unused: 0,
            };
            let mut result = MaybeUninit::<sys::GetSoundEffectParamsResult>::zeroed();
            let func = self.api.GetSoundEffectParams.expect("GetSoundEffectParams function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.success
            })
        }
    }

    pub fn set_sound_effect_params(&self, params: sys::SoundEffectParams) -> Result<bool, Error> {
        unsafe {
            let query = sys::SetSoundEffectParamsQuery {
                params,
            };
            let mut result = MaybeUninit::<sys::SetSoundEffectParamsResult>::zeroed();
            let func = self.api.SetSoundEffectParams.expect("SetSoundEffectParams function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.success
            })
        }
    }

    pub fn preload_sound_item(&self, sound_name: &str) -> Result<bool, Error> {
        unsafe {
            let sound_name_cstr = std::ffi::CString::new(sound_name).map_err(|_| Error::invalid_argument("sound_name"))?;
            let query = sys::PreloadSoundItemQuery {
                soundName: sound_name_cstr.as_ptr(),
            };
            let mut result = MaybeUninit::<sys::PreloadSoundItemResult>::zeroed();
            let func = self.api.PreloadSoundItem.expect("PreloadSoundItem function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.success
            })
        }
    }

    pub fn get_sound_stream_play_time(&self) -> Result<f32, Error> {
        unsafe {
            let query = sys::GetSoundStreamPlayTimeQuery {
                _unused: 0,
            };
            let mut result = MaybeUninit::<sys::GetSoundStreamPlayTimeResult>::zeroed();
            let func = self.api.GetSoundStreamPlayTime.expect("GetSoundStreamPlayTime function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.playTime
            })
        }
    }

    pub fn play_sound_loop(&self, sound_file: &str, volume: f32, pos: sys::Float3, velocity: sys::Float3, channel: i32, fade_in: f32, keep_alive: f32) -> Result<i32, Error> {
        unsafe {
            let sound_file_cstr = std::ffi::CString::new(sound_file).map_err(|_| Error::invalid_argument("sound_file"))?;
            let query = sys::PlaySoundLoopQuery {
                soundFile: sound_file_cstr.as_ptr(),
                volume,
                pos,
                velocity,
                channel,
                fadeIn: fade_in,
                keepAlive: keep_alive,
            };
            let mut result = MaybeUninit::<sys::PlaySoundLoopResult>::zeroed();
            let func = self.api.PlaySoundLoop.expect("PlaySoundLoop function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.loop_
            })
        }
    }

    pub fn set_sound_loop(&self, r#loop: i32, volume: f32, pos: sys::Float3, velocity: sys::Float3) -> Result<bool, Error> {
        unsafe {
            let query = sys::SetSoundLoopQuery {
                loop_: r#loop,
                volume,
                pos,
                velocity,
            };
            let mut result = MaybeUninit::<sys::SetSoundLoopResult>::zeroed();
            let func = self.api.SetSoundLoop.expect("SetSoundLoop function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.playing
            })
        }
    }

    pub fn stop_sound_loop(&self, r#loop: i32, fade_out: f32) -> Result<bool, Error> {
        unsafe {
            let query = sys::StopSoundLoopQuery {
                loop_: r#loop,
                fadeOut: fade_out,
            };
            let mut result = MaybeUninit::<sys::StopSoundLoopResult>::zeroed();
            let func = self.api.StopSoundLoop.expect("StopSoundLoop function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.stopped
            })
        }
    }

    pub fn fade_to_sound_stream(&self, ogg_file: &str, volume: f32, fade_out: f32, fade_in: f32, repeat: bool, keep: bool) -> Result<bool, Error> {
        unsafe {
            let ogg_file_cstr = std::ffi::CString::new(ogg_file).map_err(|_| Error::invalid_argument("ogg_file"))?;
            let query = sys::FadeToSoundStreamQuery {
                oggFile: ogg_file_cstr.as_ptr(),
                volume,
                fadeOut: fade_out,
                fadeIn: fade_in,
                repeat,
                keep,
            };
            let mut result = MaybeUninit::<sys::FadeToSoundStreamResult>::zeroed();
            let func = self.api.FadeToSoundStream.expect("FadeToSoundStream function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.success
            })
        }
    }

    pub fn open_video(&self, path: &str) -> Result<i32, Error> {
        unsafe {
            let path_cstr = std::ffi::CString::new(path).map_err(|_| Error::invalid_argument("path"))?;
            let query = sys::OpenVideoQuery {
                path: path_cstr.as_ptr(),
            };
            let mut result = MaybeUninit::<sys::OpenVideoResult>::zeroed();
            let func = self.api.OpenVideo.expect("OpenVideo function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.dimensions
            })
        }
    }

    pub fn video_control(&self, action: i32, slot: i32) -> Result<f32, Error> {
        unsafe {
            let query = sys::VideoControlQuery {
                action,
                slot,
            };
            let mut result = MaybeUninit::<sys::VideoControlResult>::zeroed();
            let func = self.api.VideoControl.expect("VideoControl function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.seconds
            })
        }
    }

    pub fn video_frame(&self, texture: &str) -> Result<bool, Error> {
        unsafe {
            let texture_cstr = std::ffi::CString::new(texture).map_err(|_| Error::invalid_argument("texture"))?;
            let query = sys::VideoFrameQuery {
                texture: texture_cstr.as_ptr(),
            };
            let mut result = MaybeUninit::<sys::VideoFrameResult>::zeroed();
            let func = self.api.VideoFrame.expect("VideoFrame function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, {
                result.active
            })
        }
    }

}
