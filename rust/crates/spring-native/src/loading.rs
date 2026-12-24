use std::ffi::CStr;
use std::mem::MaybeUninit;

use crate::{error::Error, sys};

pub struct Loading<'a> {
    api: &'a sys::LoadingApi,
}

impl<'a> Loading<'a> {
    pub(crate) fn new(api: &'a sys::LoadingApi) -> Self {
        Self { api }
    }
}

include!(concat!(env!("OUT_DIR"), "/loading_generated.rs"));
