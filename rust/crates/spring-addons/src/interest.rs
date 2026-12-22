//! Event callins no addon implements. The first time every addon of a handler meets one with its
//! trait's default, the handler asks the engine to stop sending it
//! (`SystemControl::drop_current_callin`), as a Lua handler drops a callin no widget or gadget
//! has. A handler with a disabled addon keeps the callin: that addon may implement it.

use core::cell::Cell;

std::thread_local! {
    static UNHANDLED: Cell<bool> = const { Cell::new(false) };
}

/// Called by the trait defaults of the event callins handlers may drop.
#[doc(hidden)]
pub fn unhandled() {
    UNHANDLED.with(|unhandled| unhandled.set(true));
}

/// One dispatch of an event callin to a handler's addons.
#[derive(Default)]
pub(crate) struct Interest {
    wanted: bool,
    skipped: bool,
}

impl Interest {
    /// One enabled addon's call: whether it reached the default is noted, nested dispatches
    /// keeping their own.
    pub(crate) fn call(&mut self, f: impl FnOnce()) {
        let outer = UNHANDLED.with(|unhandled| unhandled.replace(false));
        f();
        self.wanted |= !UNHANDLED.with(|unhandled| unhandled.replace(outer));
    }

    /// An addon that is not enabled now.
    pub(crate) fn skip(&mut self) {
        self.skipped = true;
    }

    pub(crate) fn finish<E: spring::capabilities::Common>(self, spring: &spring::Spring<'_, E>) {
        if !self.wanted && !self.skipped {
            let _ = spring.system_control().drop_current_callin();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// An addon that reaches the default leaves the callin droppable; one that does not, or a
    /// skipped addon, keeps it. A nested dispatch inside an addon's call keeps its own answer.
    #[test]
    fn only_defaults_everywhere_make_a_callin_droppable() {
        let mut all_default = Interest::default();
        all_default.call(unhandled);
        all_default.call(unhandled);
        assert!(!all_default.wanted && !all_default.skipped);

        let mut one_handles = Interest::default();
        one_handles.call(unhandled);
        one_handles.call(|| {});
        assert!(one_handles.wanted);

        let mut nested = Interest::default();
        nested.call(|| {
            let mut inner = Interest::default();
            inner.call(unhandled);
            assert!(!inner.wanted);
        });
        assert!(
            nested.wanted,
            "the outer addon itself did not reach the default"
        );

        let mut skipped = Interest::default();
        skipped.call(unhandled);
        skipped.skip();
        assert!(!skipped.wanted && skipped.skipped);
    }
}
