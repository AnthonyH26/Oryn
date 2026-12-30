from oryn import Script


class Turn(Script):
    """Turns around itself."""
    speed = 24.0  # degrees per second

    def update(self, dt):
        self.entity.rotate((0, 1, 0), self.speed * dt)
