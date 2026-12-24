/// The complete result tuple returned by [`get_load_state`].
pub type GetLoadStateValue = (u32, u32, u32, u64);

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

}
