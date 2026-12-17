#pragma once

#include <cassert>
#include <cstddef>
#include <mutex>

namespace Indium {
	/** Local submission rights for one opted-in Vulkan image root. */
	class PeerTextureAdmission {
	public:
		enum class Use { Local, Acquire, Release, AcquireAndRelease };

		explicit PeerTextureAdmission(bool imported):
			_state(imported ? State::Peer : State::Local) {}

		bool admit(Use use) {
			std::scoped_lock lock(_mutex);
			switch (use) {
				case Use::Local:
					if (_state != State::Local) {
						return false;
					}
					++_localUses;
					return true;
				case Use::Acquire:
				case Use::AcquireAndRelease:
					if (_state != State::Peer) {
						return false;
					}
					_state = State::Handoff;
					return true;
				case Use::Release:
					if (_state != State::Local || _localUses != 0) {
						return false;
					}
					_state = State::Handoff;
					return true;
			}
			return false;
		}

		/** A rejected command buffer has not touched the image on the Vulkan queue. */
		void rollback(Use use) {
			std::scoped_lock lock(_mutex);
			if (use == Use::Local) {
				releaseLocalUse();
			} else {
				assert(_state == State::Handoff);
				_state = use == Use::Release ? State::Local : State::Peer;
			}
		}

		/** Local use and acquire-only reservations end at the actual queue fence. */
		void complete(Use use) {
			std::scoped_lock lock(_mutex);
			if (use == Use::Local) {
				releaseLocalUse();
			} else {
				assert(use == Use::Acquire && _state == State::Handoff);
				_state = State::Local;
			}
		}

		/** A submitted release hands off access when its synchronization can be delivered. */
		void publishRelease(bool exported) {
			std::scoped_lock lock(_mutex);
			assert(_state == State::Handoff);
			_state = exported ? State::Peer : State::Unavailable;
		}

	private:
		enum class State { Local, Peer, Handoff, Unavailable };
		std::mutex _mutex;
		State _state;
		size_t _localUses = 0;

		void releaseLocalUse() {
			assert(_state == State::Local && _localUses != 0);
			--_localUses;
		}
	};
}
