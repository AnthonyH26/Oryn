from oryn import Script, Vec3


class Door(Script):
    """Slides away when another script calls open()."""
    way = Vec3(0, 3, 0)  # where it slides to, from its place
    speed = 1.5          # metres per second

    def start(self):
        self.goal = self.entity.position

    def open(self):
        self.goal = self.entity.position + self.way

    def update(self, dt):
        if self.entity.position != self.goal:
            self.entity.position = self.entity.position.towards(self.goal, self.speed * dt)
