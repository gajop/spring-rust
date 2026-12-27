/// The complete result tuple returned by [`get_load_state`].
pub type GetLoadStateValue = (u32, u32, u32, u64);

/// The complete result tuple returned by [`get_load_player`].
pub type GetLoadPlayerValue = (bool, u32, u32, u32, u32, u32, u32, u32, u32, u32, Option<String>);

/// The complete result tuple returned by [`get_start_wait`].
pub type GetStartWaitValue = (bool, u32, u32, u32, u32, u32, bool, i64);

impl<'a> Loading<'a> {
    pub fn get_load_state(&self) -> Result<GetLoadStateValue, Error> {
        unsafe {
            let query = sys::GetLoadStateQuery {
                _unused: 0,
            };
            let mut result = MaybeUninit::<sys::GetLoadStateResult>::zeroed();
            let func = self.api.GetLoadState.expect("GetLoadState function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            let value = (
                result.phase,
                result.worldDone,
                result.worldTotal,
                result.elapsedMicros,
            );
            Error::result_or(result.error, value)
        }
    }

    pub fn set_load_stage(&self, name: &str, done: u32, total: u32) -> Result<(), Error> {
        unsafe {
            let name_cstr = std::ffi::CString::new(name).map_err(|_| Error::invalid_argument("name"))?;
            let query = sys::SetLoadStageQuery {
                name: name_cstr.as_ptr(),
                done,
                total,
            };
            let mut result = MaybeUninit::<sys::SetLoadStageResult>::zeroed();
            let func = self.api.SetLoadStage.expect("SetLoadStage function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, ())
        }
    }

    pub fn get_load_stage(&self, name: &str) -> Result<(bool, u32, u32), Error> {
        unsafe {
            let name_cstr = std::ffi::CString::new(name).map_err(|_| Error::invalid_argument("name"))?;
            let query = sys::GetLoadStageQuery {
                name: name_cstr.as_ptr(),
            };
            let mut result = MaybeUninit::<sys::GetLoadStageResult>::zeroed();
            let func = self.api.GetLoadStage.expect("GetLoadStage function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            let value = (
                result.known,
                result.done,
                result.total,
            );
            Error::result_or(result.error, value)
        }
    }

    pub fn request_world_draw(&self) -> Result<(), Error> {
        unsafe {
            let query = sys::RequestWorldDrawQuery {
                _unused: 0,
            };
            let mut result = MaybeUninit::<sys::RequestWorldDrawResult>::zeroed();
            let func = self.api.RequestWorldDraw.expect("RequestWorldDraw function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, ())
        }
    }

    pub fn draw_boot_screen(&self) -> Result<(bool, f32), Error> {
        unsafe {
            let query = sys::DrawBootScreenQuery {
                _unused: 0,
            };
            let mut result = MaybeUninit::<sys::DrawBootScreenResult>::zeroed();
            let func = self.api.DrawBootScreen.expect("DrawBootScreen function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            let value = (
                result.drawn,
                result.seconds,
            );
            Error::result_or(result.error, value)
        }
    }

    pub fn get_load_player(&self, player_id: i32) -> Result<GetLoadPlayerValue, Error> {
        unsafe {
            let query = sys::GetLoadPlayerQuery {
                playerID: player_id,
            };
            let mut result = MaybeUninit::<sys::GetLoadPlayerResult>::zeroed();
            let func = self.api.GetLoadPlayer.expect("GetLoadPlayer function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            let value = (
                result.known,
                result.connection,
                result.connections,
                result.phase,
                result.done,
                result.total,
                result.heardMs,
                result.aliveMs,
                result.changedMs,
                result.vote,
                {
                    if result.step.is_null() {
                        None
                    } else {
                        Some(CStr::from_ptr(result.step).to_string_lossy().into_owned())
                    }
                },
            );
            Error::result_or(result.error, value)
        }
    }

    pub fn get_start_wait(&self) -> Result<GetStartWaitValue, Error> {
        unsafe {
            let query = sys::GetStartWaitQuery {
                _unused: 0,
            };
            let mut result = MaybeUninit::<sys::GetStartWaitResult>::zeroed();
            let func = self.api.GetStartWait.expect("GetStartWait function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            let value = (
                result.known,
                result.players,
                result.ready,
                result.votesStart,
                result.votesCancel,
                result.needed,
                result.canStart,
                result.leftMs,
            );
            Error::result_or(result.error, value)
        }
    }

    pub fn vote_start(&self, vote: u32) -> Result<(), Error> {
        unsafe {
            let query = sys::VoteStartQuery {
                vote,
            };
            let mut result = MaybeUninit::<sys::VoteStartResult>::zeroed();
            let func = self.api.VoteStart.expect("VoteStart function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, ())
        }
    }

    pub fn show_world(&self) -> Result<(), Error> {
        unsafe {
            let query = sys::ShowWorldQuery {
                _unused: 0,
            };
            let mut result = MaybeUninit::<sys::ShowWorldResult>::zeroed();
            let func = self.api.ShowWorld.expect("ShowWorld function pointer must be initialized");
            func(&query, result.as_mut_ptr());
            let result = result.assume_init();
            Error::result_or(result.error, ())
        }
    }

}
