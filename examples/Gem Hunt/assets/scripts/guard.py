from oryn import Entity, Script, game


class Guard(Script):
    """Wanders about, follows the player on sight, and starts the level again when it catches them."""
    player: Entity | None = None
    sight = 6.0   # metres
    reach = 1.0   # metres at which the player is caught

    def start(self):
        self.chasing = False
        self.wander()

    def wander(self):
        place = game.random_walkable(self.entity.position, 8)
        if place and not self.chasing:
            self.entity.go_to(place)

    def on_arrive(self, event):
        if not self.chasing:
            game.after(1.0, self.wander)

    def sees_player(self):
        way = self.player.position - self.entity.position
        if way.length > self.sight:
            return False
        hit = game.raycast(self.entity.position, way, way.length, ignored=self.entity)
        return hit is None or hit.entity == self.player

    def update(self, dt):
        if not self.player:
            return
        if self.entity.position.distance(self.player.position) < self.reach:
            game.load_scene(game.scene)
        elif self.sees_player() != self.chasing:
            self.chasing = not self.chasing
            if self.chasing:
                self.entity.navigator.target = self.player
            else:
                self.entity.stop()
                self.wander()
