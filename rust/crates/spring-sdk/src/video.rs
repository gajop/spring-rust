/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

//! One local video at a time. Open an archive path, play, draw each frame, and stop on
//! completion, skip or shutdown. The player takes no input and never pauses simulation.
//! Encode a single RIFF AVI with MJPEG first, optionally followed by stereo PCM:
//! `ffmpeg -i input.mov -map 0:v:0 -map 0:a:0? -c:v mjpeg -q:v 5 -pix_fmt yuvj420p -c:a pcm_s16le -ar 48000 -ac 2 film.avi`.

use crate::{Result, Spring, capabilities::Render, gfx::GfxTextureParams};

#[must_use = "stop the video to release its texture"]
pub struct Video {
    size: [i32; 2],
    texture: Option<String>,
}

impl Video {
    /// Stop the previous film before opening another. Missing or unsupported files return None.
    pub fn open<E: Render>(host: &Spring<'_, E>, path: &str) -> Result<Option<Self>> {
        let dimensions = host.sound().open_video(path)?;
        Ok((dimensions > 0).then_some(Self {
            size: [dimensions >> 16, dimensions & 65535],
            texture: None,
        }))
    }

    pub fn play<E: Render>(&self, host: &Spring<'_, E>) -> Result<()> {
        host.sound().video_control(1, 0).map(|_| ())
    }

    pub fn pause<E: Render>(&self, host: &Spring<'_, E>) -> Result<()> {
        host.sound().video_control(2, 0).map(|_| ())
    }

    /// Seconds since the first frame, excluding pauses. None after the film ends.
    pub fn time<E: Render>(&self, host: &Spring<'_, E>) -> Result<Option<f32>> {
        let seconds = host.sound().video_control(0, 0)?;
        Ok((seconds >= 0.).then_some(seconds))
    }

    pub fn stop<E: Render>(self, host: &Spring<'_, E>) -> Result<()> {
        let result = host.sound().video_control(3, 0);
        if let Some(texture) = self.texture {
            host.gfx().delete_texture(&texture)?;
        }
        result.map(|_| ())
    }

    /// Update a texture for custom drawing. None at EOF. The video owns the texture.
    pub fn frame<E: Render>(&mut self, host: &Spring<'_, E>) -> Result<Option<&str>> {
        let [width, height] = self.size;
        if self.texture.is_none() {
            let params = GfxTextureParams {
                format: 0x8058,
                min_filter: 0x2601,
                mag_filter: 0x2601,
                wrap_s: 0x812f,
                wrap_t: 0x812f,
                ..Default::default()
            };
            self.texture = Some(host.gfx().create_texture(width, height, 1, params)?);
        }
        let Some(texture) = self.texture.as_deref() else {
            return Ok(None);
        };
        Ok(host.sound().video_frame(texture)?.then_some(texture))
    }

    /// Fit inside [left, bottom, width, height] in the current projection. False at EOF.
    pub fn draw<E: Render>(
        &mut self,
        host: &Spring<'_, E>,
        [left, bottom, w, h]: [f32; 4],
    ) -> Result<bool> {
        let [width, height] = self.size.map(|n| n as f32);
        let Some(texture) = self.frame(host)? else {
            return Ok(false);
        };
        let scale = (w / width).min(h / height);
        let x = (w - width * scale) * 0.5;
        let y = (h - height * scale) * 0.5;
        let gfx = host.gfx();
        gfx.color(1., 1., 1., 1.)?;
        if !gfx.bind_texture(texture, 0, true)? {
            return Ok(false);
        }
        let result = gfx.tex_rect(
            left + x,
            bottom + y,
            left + w - x,
            bottom + h - y,
            0.,
            1.,
            1.,
            0.,
        );
        let _ = gfx.bind_texture(texture, 0, false);
        result?;
        Ok(true)
    }
}
