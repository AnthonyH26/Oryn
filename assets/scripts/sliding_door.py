from oryn import Entity, Script, Vec3


class SlidingDoor(Script):
    """Opens while someone is near."""
    opens_for: Entity | None = None  # usually the player
    distance = 2.5             # metres at which it opens
    opening = Vec3(0, -1.5, 0)  # where it slides to, from its place
    speed = 3.0                # metres per second

    def start(self):
        self.closed = self.entity.position

    def update(self, dt):
        near = self.opens_for is not None and self.opens_for.exists and \
            self.opens_for.position.distance(self.closed) < self.distance
        goal = self.closed + self.opening if near else self.closed
        if self.entity.position != goal:
            self.entity.position = self.entity.position.towards(goal, self.speed * dt)
