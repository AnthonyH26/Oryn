from oryn import Script, game


class Collectible(Script):
    """Turns and floats, and is collected by a player who touches it."""
    turn_speed = 90.0    # degrees per second
    float_height = 0.1   # metres up and down
    sound = "../sounds/chime.wav"  # played when it is collected; relative to this script

    _collected = 0  # of all together
    BOBS_PER_SECOND = 0.5

    def start(self):
        Collectible._collected = 0
        self.home = self.entity.position

    def update(self, dt):
        # A triangle wave, eased at both ends.
        t = game.time * self.BOBS_PER_SECOND * 2 % 2
        t = 2 - t if t > 1 else t
        self.entity.position = self.home + (0, self.float_height * (t * t * (3 - 2 * t) * 2 - 1), 0)
        self.entity.rotate((0, 1, 0), self.turn_speed * dt)

    def on_trigger_enter(self, event):
        if not event.other or not event.other.player:
            return
        Collectible._collected += 1
        print("Collected", Collectible._collected)
        if self.sound:
            game.play_sound(self.sound, position=self.home)
        self.entity.destroy()
