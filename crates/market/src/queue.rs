use super::Reply;
use std::{
    collections::HashMap,
    sync::{Arc, Mutex},
};
use tokio::sync::oneshot;

type Waiting = Vec<oneshot::Sender<Reply>>;

// Only requests already waiting before the SELECT can share its snapshot.
// No completed response is retained. Each router has its own queue.
#[derive(Default, Clone)]
pub(super) struct Queue(Arc<Mutex<HashMap<String, Waiting>>>);

pub(super) enum Slot {
    Leader(Leader),
    Wait(oneshot::Receiver<Reply>),
    Direct,
}
pub(super) struct Leader {
    queue: Queue,
    key: Option<String>,
    waiting: Waiting,
}

impl Queue {
    pub fn join(&self, key: String) -> Slot {
        if key.len() > 512 {
            return Slot::Direct;
        }
        let mut map = self.0.lock().unwrap();
        if let Some(waiting) = map.get_mut(&key) {
            if waiting.len() >= 16 {
                return Slot::Direct;
            }
            let (tx, rx) = oneshot::channel();
            waiting.push(tx);
            return Slot::Wait(rx);
        }
        if map.len() >= 64 {
            return Slot::Direct;
        }
        map.insert(key.clone(), vec![]);
        Slot::Leader(Leader {
            queue: self.clone(),
            key: Some(key),
            waiting: vec![],
        })
    }
}
impl Leader {
    pub fn seal(&mut self) {
        if let Some(key) = self.key.take() {
            self.waiting = self
                .queue
                .0
                .lock()
                .unwrap()
                .remove(&key)
                .unwrap_or_default();
        }
    }
    pub fn publish(mut self, result: &Reply) {
        self.seal();
        for tx in self.waiting.drain(..) {
            if !tx.is_closed() {
                let _ = tx.send(result.clone());
            }
        }
    }
}
impl Drop for Leader {
    fn drop(&mut self) {
        self.seal();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn seal_before_read_and_cancel() {
        let q = Queue::default();
        let Slot::Leader(mut a) = q.join("a".into()) else {
            panic!()
        };
        let Slot::Wait(mut waiter) = q.join("a".into()) else {
            panic!()
        };
        assert!(matches!(q.join("b".into()), Slot::Leader(_)));
        a.seal();
        let Slot::Leader(b) = q.join("a".into()) else {
            panic!()
        };
        a.publish(&Ok(crate::success(123)));
        assert_eq!(waiter.try_recv().unwrap().unwrap().0["data"], 123);
        let Slot::Wait(mut later) = q.join("a".into()) else {
            panic!()
        };
        drop(b);
        assert!(matches!(
            later.try_recv(),
            Err(oneshot::error::TryRecvError::Closed)
        ));
        assert!(matches!(q.join("a".into()), Slot::Leader(_)));
    }
}
